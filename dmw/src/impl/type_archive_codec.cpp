#include "impl/type_archive_codec.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <functional>
#include <set>
#include <utility>

#include <fastcdr/Cdr.h>
#include <fastcdr/FastBuffer.h>
#include <fastcdr/config.h>
#include <fastrtps/types/TypeObjectFactory.h>
#include <openssl/evp.h>

#include "dmw/error.hpp"
#include "impl/runtime_type_access.hpp"
#include "impl/type_archive_access.hpp"
#include "impl/type_identity.hpp"

namespace dmw::impl {

namespace xt = eprosima::fastrtps::types;

namespace {

constexpr std::size_t kMaxInnerWorkSteps = 16384;
constexpr std::uint32_t kMaxArrayRank = 32;
constexpr std::uint32_t kMaxMemberNameLen = 257;

bool is_hashed_id(const xt::TypeIdentifier& id) noexcept {
    return id._d() == xt::EK_COMPLETE || id._d() == xt::EK_MINIMAL;
}

Result<std::array<std::uint8_t, 16>> compute_md5(const std::uint8_t* data, std::size_t size) {
    std::array<std::uint8_t, 16> digest{};
    unsigned int out_len = 0;
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    if (!ctx) {
        return Result<std::array<std::uint8_t, 16>>::failure(
            Error(ErrorCode::ResourceExhausted, "Failed to allocate EVP_MD_CTX"));
    }
    const bool ok = EVP_DigestInit_ex(ctx, EVP_md5(), nullptr) == 1 &&
                    EVP_DigestUpdate(ctx, data, size) == 1 &&
                    EVP_DigestFinal_ex(ctx, digest.data(), &out_len) == 1 && out_len == 16;
    EVP_MD_CTX_free(ctx);
    if (!ok) {
        return Result<std::array<std::uint8_t, 16>>::failure(
            Error(ErrorCode::ProtocolFault, "MD5 digest computation failed"));
    }
    return Result<std::array<std::uint8_t, 16>>::success(digest);
}

/// Bounded zero-allocation inner DDS_CDR LE grammar scanner executed BEFORE any
/// Fast DDS native TypeIdentifier/TypeObject deserialization (G-TA preflight).
class InnerPreflightScanner {
public:
    InnerPreflightScanner(
        ByteView bytes, std::size_t max_depth, std::size_t max_elements) noexcept
    : data_(bytes.data()),
      size_(bytes.size()),
      max_depth_(max_depth),
      max_elements_(std::min<std::size_t>(max_elements, 4096U)) {}

    Result<void> scan_identifier() {
        auto r = scan_id(0);
        if (!r) return r;
        return check_done();
    }

    Result<void> scan_object() {
        auto r = scan_obj();
        if (!r) return r;
        return check_done();
    }

private:
    Result<void> tick() {
        if (++steps_ > kMaxInnerWorkSteps) {
            return Result<void>::failure(Error(
                ErrorCode::ResourceExhausted,
                "TypeArchive inner grammar exceeded work step budget"));
        }
        return Result<void>::success();
    }

    Result<void> need(std::size_t n) const {
        if (pos_ > size_ || n > size_ - pos_) {
            return Result<void>::failure(
                Error(ErrorCode::ProtocolFault, "TypeArchive inner field is truncated"));
        }
        return Result<void>::success();
    }

    Result<void> align(std::size_t a) {
        const std::size_t pad = (a - (pos_ % a)) % a;
        auto ok = need(pad);
        if (!ok) return ok;
        for (std::size_t i = 0; i < pad; ++i) {
            if (data_[pos_++] != 0) {
                return Result<void>::failure(Error(
                    ErrorCode::ProtocolFault,
                    "TypeArchive inner CDR alignment padding is non-zero"));
            }
        }
        return Result<void>::success();
    }

    Result<void> raw(std::size_t n) {
        auto ok = need(n);
        if (!ok) return ok;
        pos_ += n;
        return Result<void>::success();
    }

    Result<std::uint64_t> read_le(std::size_t n) {
        auto a = align(n);
        if (!a) return Result<std::uint64_t>::failure(a.error());
        auto ok = need(n);
        if (!ok) return Result<std::uint64_t>::failure(ok.error());
        std::uint64_t val = 0;
        for (std::size_t i = 0; i < n; ++i) {
            val |= static_cast<std::uint64_t>(data_[pos_++]) << (8U * i);
        }
        return Result<std::uint64_t>::success(val);
    }

    Result<std::uint8_t> u8() {
        auto v = read_le(1);
        if (!v) return Result<std::uint8_t>::failure(v.error());
        return Result<std::uint8_t>::success(static_cast<std::uint8_t>(v.value()));
    }

    Result<std::uint32_t> read_count(std::size_t limit) {
        auto v = read_le(4);
        if (!v) return Result<std::uint32_t>::failure(v.error());
        const auto n = static_cast<std::uint32_t>(v.value());
        if (n > limit) {
            return Result<std::uint32_t>::failure(
                Error(ErrorCode::ResourceExhausted, "TypeArchive inner sequence exceeds bound"));
        }
        return Result<std::uint32_t>::success(n);
    }

    Result<void> read_flags() {
        auto v = read_le(2);
        return v ? Result<void>::success() : Result<void>::failure(v.error());
    }

    Result<void> read_string(std::size_t max_len = 65535U) {
        auto n_res = read_count(max_len);
        if (!n_res) return Result<void>::failure(n_res.error());
        const std::uint32_t n = n_res.value();
        if (n == 0) {
            return Result<void>::failure(
                Error(ErrorCode::ProtocolFault, "TypeArchive inner string has zero length"));
        }
        auto ok = need(n);
        if (!ok) return ok;
        if (data_[pos_ + n - 1] != 0) {
            return Result<void>::failure(Error(
                ErrorCode::ProtocolFault, "TypeArchive inner string missing NUL terminator"));
        }
        for (std::uint32_t i = 0; i + 1 < n; ++i) {
            if (data_[pos_ + i] == 0) {
                return Result<void>::failure(
                    Error(ErrorCode::ProtocolFault, "TypeArchive inner string has embedded NUL"));
            }
        }
        pos_ += n;
        return Result<void>::success();
    }

    template <typename Fn>
    Result<void> read_seq(Fn&& fn, std::size_t max_n) {
        auto n_res = read_count(max_n);
        if (!n_res) return Result<void>::failure(n_res.error());
        for (std::uint32_t i = 0; i < n_res.value(); ++i) {
            auto t = tick();
            if (!t) return t;
            auto r = fn();
            if (!r) return r;
        }
        return Result<void>::success();
    }

    Result<void> scan_id(std::size_t depth) {
        auto t = tick();
        if (!t) return t;
        if (depth > max_depth_) {
            return Result<void>::failure(Error(
                ErrorCode::ResourceExhausted, "TypeArchive TypeIdentifier depth exceeds policy"));
        }
        auto k_res = u8();
        if (!k_res) return Result<void>::failure(k_res.error());
        const std::uint8_t k = k_res.value();
        switch (k) {
            case 0x00:
            case 0x01:
            case 0x02:
            case 0x03:
            case 0x04:
            case 0x05:
            case 0x06:
            case 0x07:
            case 0x08:
            case 0x09:
            case 0x0A:
            case 0x0B:
            case 0x0C:
            case 0x0D:
            case 0x10:
            case 0x11:
                return Result<void>::success();
            case 0xF1:
            case 0xF2:
                return raw(14);
            case 0x70:
            case 0x72: {
                auto v = read_le(1);
                return v ? Result<void>::success() : Result<void>::failure(v.error());
            }
            case 0x71:
            case 0x73: {
                auto v = read_le(4);
                return v ? Result<void>::success() : Result<void>::failure(v.error());
            }
            case 0x80:
            case 0x81:
            case 0x90:
            case 0x91:
            case 0xA0:
            case 0xA1: {
                auto eq = u8();
                if (!eq) return Result<void>::failure(eq.error());
                auto fl = read_flags();
                if (!fl) return fl;
                const std::size_t w = (k & 1U) ? 4U : 1U;
                if (k == 0x90 || k == 0x91) {
                    auto rank = read_count(kMaxArrayRank);
                    if (!rank) return Result<void>::failure(rank.error());
                    if (rank.value() == 0) {
                        return Result<void>::failure(
                            Error(ErrorCode::ProtocolFault, "TypeArchive array has zero rank"));
                    }
                    std::uint64_t product = 1;
                    for (std::uint32_t i = 0; i < rank.value(); ++i) {
                        auto dim = read_le(w);
                        if (!dim) return Result<void>::failure(dim.error());
                        if (dim.value() == 0 || dim.value() > 0xFFFFFFFFULL / product) {
                            return Result<void>::failure(Error(
                                ErrorCode::ProtocolFault,
                                "TypeArchive array bound is zero or overflows"));
                        }
                        product *= dim.value();
                    }
                } else {
                    auto bnd = read_le(w);
                    if (!bnd) return Result<void>::failure(bnd.error());
                }
                auto child = scan_id(depth + 1);
                if (!child) return child;
                if (k == 0xA0 || k == 0xA1) {
                    auto kf = read_flags();
                    if (!kf) return kf;
                    auto kid = scan_id(depth + 1);
                    if (!kid) return kid;
                }
                return Result<void>::success();
            }
            case 0xB0:
                return Result<void>::failure(Error(
                    ErrorCode::Unsupported,
                    "TypeArchive Format 1.0 rejects Strongly Connected Components (SCC)"));
            default:
                return Result<void>::failure(Error(
                    ErrorCode::ProtocolFault, "Unknown TypeIdentifier discriminator in archive"));
        }
    }

    Result<void> scan_annotation_value() {
        auto t = tick();
        if (!t) return t;
        auto d = u8();
        if (!d) return Result<void>::failure(d.error());
        switch (d.value()) {
            case 0x00:
                return Result<void>::success();
            case 0x01: {
                auto b = u8();
                if (!b) return Result<void>::failure(b.error());
                if (b.value() > 1) {
                    return Result<void>::failure(Error(
                        ErrorCode::ProtocolFault, "Invalid boolean annotation value in archive"));
                }
                return Result<void>::success();
            }
            case 0x02:
            case 0x10: {
                auto v = read_le(1);
                return v ? Result<void>::success() : Result<void>::failure(v.error());
            }
            case 0x03:
            case 0x06: {
                auto v = read_le(2);
                return v ? Result<void>::success() : Result<void>::failure(v.error());
            }
            case 0x11:
                return Result<void>::failure(Error(
                    ErrorCode::Unsupported,
                    "char16 annotation parameter is unsupported across Fast DDS 2.6/2.14"));
            case 0x04:
            case 0x07:
            case 0x09:
            case 0x40: {
                auto v = read_le(4);
                return v ? Result<void>::success() : Result<void>::failure(v.error());
            }
            case 0x05:
            case 0x08:
            case 0x0A: {
                auto v = read_le(8);
                return v ? Result<void>::success() : Result<void>::failure(v.error());
            }
            case 0x0B:
                return Result<void>::failure(Error(
                    ErrorCode::Unsupported,
                    "float128 annotation parameter is unsupported in Format 1.0"));
            case 0x20:
                return read_string();
            case 0x21:
                return Result<void>::failure(Error(
                    ErrorCode::Unsupported,
                    "string16 annotation parameter is unsupported across Fast DDS 2.6/2.14"));
            default:
                return Result<void>::failure(
                    Error(ErrorCode::ProtocolFault, "Unknown AnnotationParameterValue arm"));
        }
    }

    Result<void> scan_annotations() {
        return read_seq(
            [this]() -> Result<void> {
                auto id = scan_id(0);
                if (!id) return id;
                return read_seq(
                    [this]() -> Result<void> {
                        auto h = raw(4);
                        if (!h) return h;
                        return scan_annotation_value();
                    },
                    max_elements_);
            },
            max_elements_);
    }

    Result<void> scan_type_builtin() {
        auto s1 = read_string();
        if (!s1) return s1;
        auto s2 = read_string();
        if (!s2) return s2;
        return read_string();
    }

    Result<void> scan_member_builtin() {
        auto s1 = read_string();
        if (!s1) return s1;
        auto v1 = scan_annotation_value();
        if (!v1) return v1;
        auto v2 = scan_annotation_value();
        if (!v2) return v2;
        return read_string();
    }

    Result<void> scan_type_detail() {
        auto b = scan_type_builtin();
        if (!b) return b;
        auto a = scan_annotations();
        if (!a) return a;
        return read_string(kMaxMemberNameLen);
    }

    Result<void> scan_member_detail(bool complete) {
        if (complete) {
            auto n = read_string(kMaxMemberNameLen);
            if (!n) return n;
            auto b = scan_member_builtin();
            if (!b) return b;
            return scan_annotations();
        }
        return raw(4);
    }

    Result<void> scan_element(bool complete) {
        auto f = read_flags();
        if (!f) return f;
        auto id = scan_id(0);
        if (!id) return id;
        if (complete) {
            auto b = scan_member_builtin();
            if (!b) return b;
            return scan_annotations();
        }
        return Result<void>::success();
    }

    Result<void> scan_obj() {
        auto eq = u8();
        if (!eq) return Result<void>::failure(eq.error());
        if (eq.value() != 0xF1 && eq.value() != 0xF2) {
            return Result<void>::failure(
                Error(ErrorCode::ProtocolFault, "TypeArchive TypeObject discriminator invalid"));
        }
        const bool complete = (eq.value() == 0xF2);
        auto kind = u8();
        if (!kind) return Result<void>::failure(kind.error());
        auto flags = read_flags();
        if (!flags) return flags;

        switch (kind.value()) {
            case 0x30: {  // TK_ALIAS
                if (complete) {
                    auto td = scan_type_detail();
                    if (!td) return td;
                }
                auto bf = read_flags();
                if (!bf) return bf;
                auto rid = scan_id(0);
                if (!rid) return rid;
                if (complete) {
                    auto mb = scan_member_builtin();
                    if (!mb) return mb;
                    auto ma = scan_annotations();
                    if (!ma) return ma;
                }
                return Result<void>::success();
            }
            case 0x50: {  // TK_ANNOTATION
                if (complete) {
                    auto nm = read_string(kMaxMemberNameLen);
                    if (!nm) return nm;
                }
                return read_seq(
                    [this]() -> Result<void> {
                        auto f = read_flags();
                        if (!f) return f;
                        auto id = scan_id(0);
                        if (!id) return id;
                        auto n = read_string(kMaxMemberNameLen);
                        if (!n) return n;
                        return scan_annotation_value();
                    },
                    max_elements_);
            }
            case 0x51: {  // TK_STRUCTURE
                auto base = scan_id(0);
                if (!base) return base;
                if (complete) {
                    auto td = scan_type_detail();
                    if (!td) return td;
                }
                return read_seq(
                    [this, complete]() -> Result<void> {
                        auto mid = read_le(4);
                        if (!mid) return Result<void>::failure(mid.error());
                        auto mf = read_flags();
                        if (!mf) return mf;
                        auto tid = scan_id(0);
                        if (!tid) return tid;
                        return scan_member_detail(complete);
                    },
                    max_elements_);
            }
            case 0x52: {  // TK_UNION
                if (complete) {
                    auto td = scan_type_detail();
                    if (!td) return td;
                }
                auto df = read_flags();
                if (!df) return df;
                auto dtid = scan_id(0);
                if (!dtid) return dtid;
                if (complete) {
                    auto tb = scan_type_builtin();
                    if (!tb) return tb;
                    auto ta = scan_annotations();
                    if (!ta) return ta;
                }
                return read_seq(
                    [this, complete]() -> Result<void> {
                        auto mid = read_le(4);
                        if (!mid) return Result<void>::failure(mid.error());
                        auto mf = read_flags();
                        if (!mf) return mf;
                        auto tid = scan_id(0);
                        if (!tid) return tid;
                        auto labels = read_seq(
                            [this]() -> Result<void> {
                                auto l = read_le(4);
                                return l ? Result<void>::success()
                                         : Result<void>::failure(l.error());
                            },
                            max_elements_);
                        if (!labels) return labels;
                        return scan_member_detail(complete);
                    },
                    max_elements_);
            }
            case 0x60:  // TK_SEQUENCE
            case 0x61:  // TK_ARRAY
            case 0x62:  // TK_MAP
            {
                if (kind.value() == 0x61) {
                    auto rank = read_count(kMaxArrayRank);
                    if (!rank) return Result<void>::failure(rank.error());
                    if (rank.value() == 0) {
                        return Result<void>::failure(
                            Error(ErrorCode::ProtocolFault, "TypeArchive array object rank is 0"));
                    }
                    std::uint64_t prod = 1;
                    for (std::uint32_t i = 0; i < rank.value(); ++i) {
                        auto dim = read_le(4);
                        if (!dim) return Result<void>::failure(dim.error());
                        if (dim.value() == 0 || dim.value() > 0xFFFFFFFFULL / prod) {
                            return Result<void>::failure(Error(
                                ErrorCode::ProtocolFault,
                                "TypeArchive array object bound invalid"));
                        }
                        prod *= dim.value();
                    }
                } else {
                    auto bnd = read_le(4);
                    if (!bnd) return Result<void>::failure(bnd.error());
                }
                if (complete) {
                    auto td = scan_type_detail();
                    if (!td) return td;
                }
                if (kind.value() == 0x62) {
                    auto key = scan_element(complete);
                    if (!key) return key;
                }
                return scan_element(complete);
            }
            case 0x40: {  // TK_ENUM
                auto bw = read_le(2);
                if (!bw) return Result<void>::failure(bw.error());
                if (complete) {
                    auto td = scan_type_detail();
                    if (!td) return td;
                }
                return read_seq(
                    [this, complete]() -> Result<void> {
                        auto val = read_le(4);
                        if (!val) return Result<void>::failure(val.error());
                        auto fl = read_flags();
                        if (!fl) return fl;
                        return scan_member_detail(complete);
                    },
                    max_elements_);
            }
            case 0x41: {  // TK_BITMASK
                auto bw = read_le(2);
                if (!bw) return Result<void>::failure(bw.error());
                if (complete) {
                    auto td = scan_type_detail();
                    if (!td) return td;
                }
                return read_seq(
                    [this, complete]() -> Result<void> {
                        auto pos = read_le(2);
                        if (!pos) return Result<void>::failure(pos.error());
                        auto fl = read_flags();
                        if (!fl) return fl;
                        return scan_member_detail(complete);
                    },
                    max_elements_);
            }
            case 0x53: {  // TK_BITSET
                auto base = scan_id(0);
                if (!base) return base;
                if (complete) {
                    auto td = scan_type_detail();
                    if (!td) return td;
                }
                return read_seq(
                    [this, complete]() -> Result<void> {
                        auto pos = read_le(2);
                        if (!pos) return Result<void>::failure(pos.error());
                        auto fl = read_flags();
                        if (!fl) return fl;
                        auto bc = read_le(1);
                        if (!bc) return Result<void>::failure(bc.error());
                        auto tk = read_le(1);
                        if (!tk) return Result<void>::failure(tk.error());
                        return scan_member_detail(complete);
                    },
                    max_elements_);
            }
            default:
                return Result<void>::failure(
                    Error(ErrorCode::ProtocolFault, "Unknown TypeObject kind in archive"));
        }
    }

    Result<void> check_done() const {
        if (pos_ != size_) {
            return Result<void>::failure(
                Error(ErrorCode::ProtocolFault, "Trailing bytes in TypeArchive inner field"));
        }
        return Result<void>::success();
    }

    const std::uint8_t* data_;
    std::size_t size_;
    std::size_t pos_{0};
    std::size_t steps_{0};
    std::size_t max_depth_;
    std::size_t max_elements_;
};

using IdVisitor = std::function<void(const xt::TypeIdentifier&)>;

void visit_annotations(const xt::AppliedAnnotationSeq& seq, const IdVisitor& visit) {
    for (const auto& a : seq) {
        visit(a.annotation_typeid());
    }
}

template <typename DetailT>
void visit_detail(const DetailT& d, const IdVisitor& visit) {
    visit_annotations(d.ann_custom(), visit);
}

template <typename InnerObjT>
bool visit_common_edges(const InnerObjT& o, const IdVisitor& visit) {
    switch (o._d()) {
        case xt::TK_STRUCTURE: {
            const auto& s = o.struct_type();
            visit(s.header().base_type());
            for (const auto& m : s.member_seq()) visit(m.common().member_type_id());
            return true;
        }
        case xt::TK_UNION: {
            const auto& u = o.union_type();
            visit(u.discriminator().common().type_id());
            for (const auto& m : u.member_seq()) visit(m.common().type_id());
            return true;
        }
        case xt::TK_ALIAS:
            visit(o.alias_type().body().common().related_type());
            return true;
        case xt::TK_ANNOTATION:
            for (const auto& m : o.annotation_type().member_seq()) {
                visit(m.common().member_type_id());
            }
            return true;
        case xt::TK_ARRAY:
            visit(o.array_type().element().common().type());
            return true;
        case xt::TK_SEQUENCE:
            visit(o.sequence_type().element().common().type());
            return true;
        case xt::TK_MAP:
            visit(o.map_type().key().common().type());
            visit(o.map_type().element().common().type());
            return true;
        case xt::TK_BITSET:
            visit(o.bitset_type().header().base_type());
            return true;
        case xt::TK_ENUM:
        case xt::TK_BITMASK:
            return true;
        default:
            return false;
    }
}

bool visit_object_edges(const xt::TypeObject& obj, const IdVisitor& visit) {
    if (obj._d() == xt::EK_MINIMAL) {
        return visit_common_edges(obj.minimal(), visit);
    }
    if (obj._d() != xt::EK_COMPLETE) return false;
    const auto& c = obj.complete();
    if (!visit_common_edges(c, visit)) return false;
    switch (c._d()) {
        case xt::TK_STRUCTURE:
            visit_detail(c.struct_type().header().detail(), visit);
            for (const auto& m : c.struct_type().member_seq()) visit_detail(m.detail(), visit);
            break;
        case xt::TK_UNION:
            visit_detail(c.union_type().header().detail(), visit);
            visit_annotations(c.union_type().discriminator().ann_custom(), visit);
            for (const auto& m : c.union_type().member_seq()) visit_detail(m.detail(), visit);
            break;
        case xt::TK_ALIAS:
            visit_detail(c.alias_type().header().detail(), visit);
            visit_annotations(c.alias_type().body().ann_custom(), visit);
            break;
        case xt::TK_ARRAY:
            visit_detail(c.array_type().header().detail(), visit);
            visit_detail(c.array_type().element().detail(), visit);
            break;
        case xt::TK_SEQUENCE:
            visit_detail(c.sequence_type().header().detail(), visit);
            visit_detail(c.sequence_type().element().detail(), visit);
            break;
        case xt::TK_MAP:
            visit_detail(c.map_type().header().detail(), visit);
            visit_detail(c.map_type().key().detail(), visit);
            visit_detail(c.map_type().element().detail(), visit);
            break;
        case xt::TK_ENUM:
            visit_detail(c.enumerated_type().header().detail(), visit);
            for (const auto& m : c.enumerated_type().literal_seq()) visit_detail(m.detail(), visit);
            break;
        case xt::TK_BITMASK:
            visit_detail(c.bitmask_type().header().detail(), visit);
            for (const auto& m : c.bitmask_type().flag_seq()) visit_detail(m.detail(), visit);
            break;
        case xt::TK_BITSET:
            visit_detail(c.bitset_type().header().detail(), visit);
            for (const auto& m : c.bitset_type().field_seq()) visit_detail(m.detail(), visit);
            break;
        case xt::TK_ANNOTATION:
            break;
        default:
            return false;
    }
    return true;
}

Result<void> visit_inline_edges(const xt::TypeIdentifier& id, const IdVisitor& visit) {
    auto child = [&](const xt::TypeIdentifier* p) -> Result<void> {
        if (!p) {
            return Result<void>::failure(
                Error(ErrorCode::ProtocolFault, "Inline TypeIdentifier missing child"));
        }
        visit(*p);
        return Result<void>::success();
    };
    switch (id._d()) {
        case xt::TI_PLAIN_ARRAY_SMALL:
            return child(id.array_sdefn().element_identifier());
        case xt::TI_PLAIN_ARRAY_LARGE:
            return child(id.array_ldefn().element_identifier());
        case xt::TI_PLAIN_SEQUENCE_SMALL:
            return child(id.seq_sdefn().element_identifier());
        case xt::TI_PLAIN_SEQUENCE_LARGE:
            return child(id.seq_ldefn().element_identifier());
        case xt::TI_PLAIN_MAP_SMALL: {
            auto k = child(id.map_sdefn().key_identifier());
            if (!k) return k;
            return child(id.map_sdefn().element_identifier());
        }
        case xt::TI_PLAIN_MAP_LARGE: {
            auto k = child(id.map_ldefn().key_identifier());
            if (!k) return k;
            return child(id.map_ldefn().element_identifier());
        }
        case xt::TI_STRONGLY_CONNECTED_COMPONENT:
            return Result<void>::failure(
                Error(ErrorCode::Unsupported, "SCC TypeIdentifier unsupported in Format 1.0"));
        default: {
            const auto k = id._d();
            if (k <= 0x0D || k == 0x10 || k == 0x11 || (k >= 0x70 && k <= 0x73)) {
                return Result<void>::success();
            }
            return Result<void>::failure(
                Error(ErrorCode::ProtocolFault, "Unknown inline TypeIdentifier discriminator"));
        }
    }
}

std::uint8_t object_type_kind(const xt::TypeObject& o) noexcept {
    return (o._d() == xt::EK_MINIMAL) ? o.minimal()._d() : o.complete()._d();
}

}  // namespace

Result<std::vector<std::uint8_t>> encode_type_identifier_compat(
    const xt::TypeIdentifier& id, std::size_t max_bytes) {
    if (max_bytes == 0) {
        return Result<std::vector<std::uint8_t>>::failure(
            Error(ErrorCode::ResourceExhausted, "TypeIdentifier budget is zero"));
    }
    try {
        std::vector<std::uint8_t> buf(max_bytes);
        eprosima::fastcdr::FastBuffer fb(reinterpret_cast<char*>(buf.data()), buf.size());
#if FASTCDR_VERSION_MAJOR >= 2
        eprosima::fastcdr::Cdr cdr(
            fb, eprosima::fastcdr::Cdr::LITTLE_ENDIANNESS,
            eprosima::fastcdr::CdrVersion::XCDRv1);
        cdr.set_encoding_flag(eprosima::fastcdr::EncodingAlgorithmFlag::PLAIN_CDR);
        id.serialize(cdr);
        const std::size_t len = cdr.get_serialized_data_length();
#else
        eprosima::fastcdr::Cdr cdr(
            fb, eprosima::fastcdr::Cdr::LITTLE_ENDIANNESS, eprosima::fastcdr::Cdr::DDS_CDR);
        id.serialize(cdr);
        const std::size_t len = cdr.getSerializedDataLength();
#endif
        if (len == 0 || len > max_bytes) {
            return Result<std::vector<std::uint8_t>>::failure(
                Error(ErrorCode::ResourceExhausted, "Serialized TypeIdentifier exceeds policy"));
        }
        buf.resize(len);
        return Result<std::vector<std::uint8_t>>::success(std::move(buf));
    } catch (const std::bad_alloc&) {
        throw;
    } catch (...) {
        return Result<std::vector<std::uint8_t>>::failure(
            Error(ErrorCode::ResourceExhausted, "TypeIdentifier serialization failed or overflowed"));
    }
}

Result<std::vector<std::uint8_t>> encode_type_object_compat(
    const xt::TypeObject& obj, std::size_t max_bytes) {
    if (max_bytes == 0) {
        return Result<std::vector<std::uint8_t>>::failure(
            Error(ErrorCode::ResourceExhausted, "TypeObject budget is zero"));
    }
    try {
        std::vector<std::uint8_t> buf(max_bytes);
        eprosima::fastcdr::FastBuffer fb(reinterpret_cast<char*>(buf.data()), buf.size());
#if FASTCDR_VERSION_MAJOR >= 2
        eprosima::fastcdr::Cdr cdr(
            fb, eprosima::fastcdr::Cdr::LITTLE_ENDIANNESS,
            eprosima::fastcdr::CdrVersion::XCDRv1);
        cdr.set_encoding_flag(eprosima::fastcdr::EncodingAlgorithmFlag::PLAIN_CDR);
        obj.serialize(cdr);
        const std::size_t len = cdr.get_serialized_data_length();
#else
        eprosima::fastcdr::Cdr cdr(
            fb, eprosima::fastcdr::Cdr::LITTLE_ENDIANNESS, eprosima::fastcdr::Cdr::DDS_CDR);
        obj.serialize(cdr);
        const std::size_t len = cdr.getSerializedDataLength();
#endif
        if (len == 0 || len > max_bytes) {
            return Result<std::vector<std::uint8_t>>::failure(
                Error(ErrorCode::ResourceExhausted, "Serialized TypeObject exceeds policy"));
        }
        buf.resize(len);
        return Result<std::vector<std::uint8_t>>::success(std::move(buf));
    } catch (const std::bad_alloc&) {
        throw;
    } catch (...) {
        return Result<std::vector<std::uint8_t>>::failure(
            Error(ErrorCode::ResourceExhausted, "TypeObject serialization failed or overflowed"));
    }
}

Result<xt::TypeIdentifier> decode_type_identifier_compat(
    ByteView bytes, const ExtensionResourcePolicy& limits) {
    if (!bytes.valid() || bytes.empty()) {
        return Result<xt::TypeIdentifier>::failure(
            Error(ErrorCode::ProtocolFault, "TypeIdentifier bytes are empty"));
    }
    if (bytes.size() > limits.max_type_identifier_bytes) {
        return Result<xt::TypeIdentifier>::failure(
            Error(ErrorCode::ResourceExhausted, "TypeIdentifier exceeds max_type_identifier_bytes"));
    }
    InnerPreflightScanner scanner(
        bytes, limits.max_dynamic_value_depth, limits.max_dynamic_sequence_elements);
    auto pre = scanner.scan_identifier();
    if (!pre) return Result<xt::TypeIdentifier>::failure(pre.error());

    try {
        eprosima::fastcdr::FastBuffer fb(
            const_cast<char*>(reinterpret_cast<const char*>(bytes.data())), bytes.size());
        xt::TypeIdentifier out;
#if FASTCDR_VERSION_MAJOR >= 2
        eprosima::fastcdr::Cdr cdr(
            fb, eprosima::fastcdr::Cdr::LITTLE_ENDIANNESS,
            eprosima::fastcdr::CdrVersion::XCDRv1);
        cdr.set_encoding_flag(eprosima::fastcdr::EncodingAlgorithmFlag::PLAIN_CDR);
        out.deserialize(cdr);
        const std::size_t consumed = cdr.get_serialized_data_length();
#else
        eprosima::fastcdr::Cdr cdr(
            fb, eprosima::fastcdr::Cdr::LITTLE_ENDIANNESS, eprosima::fastcdr::Cdr::DDS_CDR);
        out.deserialize(cdr);
        const std::size_t consumed = cdr.getSerializedDataLength();
#endif
        if (consumed != bytes.size()) {
            return Result<xt::TypeIdentifier>::failure(Error(
                ErrorCode::ProtocolFault, "TypeIdentifier deserialization did not consume exact bytes"));
        }
        auto reenc = encode_type_identifier_compat(out, limits.max_type_identifier_bytes);
        if (!reenc) return Result<xt::TypeIdentifier>::failure(reenc.error());
        if (reenc.value().size() != bytes.size() ||
            std::memcmp(reenc.value().data(), bytes.data(), bytes.size()) != 0) {
            return Result<xt::TypeIdentifier>::failure(Error(
                ErrorCode::ProtocolFault, "TypeIdentifier failed canonical re-encode check"));
        }
        return Result<xt::TypeIdentifier>::success(std::move(out));
    } catch (const std::bad_alloc&) {
        throw;
    } catch (...) {
        return Result<xt::TypeIdentifier>::failure(
            Error(ErrorCode::ProtocolFault, "Native TypeIdentifier deserialization failed"));
    }
}

Result<xt::TypeObject> decode_type_object_compat(
    ByteView bytes, const ExtensionResourcePolicy& limits) {
    if (!bytes.valid() || bytes.empty()) {
        return Result<xt::TypeObject>::failure(
            Error(ErrorCode::ProtocolFault, "TypeObject bytes are empty"));
    }
    if (bytes.size() > limits.max_type_object_bytes) {
        return Result<xt::TypeObject>::failure(
            Error(ErrorCode::ResourceExhausted, "TypeObject exceeds max_type_object_bytes"));
    }
    InnerPreflightScanner scanner(
        bytes, limits.max_dynamic_value_depth, limits.max_dynamic_sequence_elements);
    auto pre = scanner.scan_object();
    if (!pre) return Result<xt::TypeObject>::failure(pre.error());

    try {
        eprosima::fastcdr::FastBuffer fb(
            const_cast<char*>(reinterpret_cast<const char*>(bytes.data())), bytes.size());
        xt::TypeObject out;
#if FASTCDR_VERSION_MAJOR >= 2
        eprosima::fastcdr::Cdr cdr(
            fb, eprosima::fastcdr::Cdr::LITTLE_ENDIANNESS,
            eprosima::fastcdr::CdrVersion::XCDRv1);
        cdr.set_encoding_flag(eprosima::fastcdr::EncodingAlgorithmFlag::PLAIN_CDR);
        out.deserialize(cdr);
        const std::size_t consumed = cdr.get_serialized_data_length();
#else
        eprosima::fastcdr::Cdr cdr(
            fb, eprosima::fastcdr::Cdr::LITTLE_ENDIANNESS, eprosima::fastcdr::Cdr::DDS_CDR);
        out.deserialize(cdr);
        const std::size_t consumed = cdr.getSerializedDataLength();
#endif
        if (consumed != bytes.size()) {
            return Result<xt::TypeObject>::failure(Error(
                ErrorCode::ProtocolFault, "TypeObject deserialization did not consume exact bytes"));
        }
        auto reenc = encode_type_object_compat(out, limits.max_type_object_bytes);
        if (!reenc) return Result<xt::TypeObject>::failure(reenc.error());
        if (reenc.value().size() != bytes.size() ||
            std::memcmp(reenc.value().data(), bytes.data(), bytes.size()) != 0) {
            return Result<xt::TypeObject>::failure(Error(
                ErrorCode::ProtocolFault, "TypeObject failed canonical re-encode check"));
        }
        return Result<xt::TypeObject>::success(std::move(out));
    } catch (const std::bad_alloc&) {
        throw;
    } catch (...) {
        return Result<xt::TypeObject>::failure(
            Error(ErrorCode::ProtocolFault, "Native TypeObject deserialization failed"));
    }
}

std::size_t estimate_archive_encoded_bytes(const TypeArchive& archive) noexcept {
    if (!archive.valid()) return 0;
    std::size_t total = 16U;  // magic + major + minor + codec + flags
    const auto& root = archive.root_identity();
    total += 4U + root.wire_type_name().size();
    total += 4U + (root.minimal_identifier().valid() ? root.minimal_identifier().bytes().size() : 0U);
    total += 4U + (root.complete_identifier().valid() ? root.complete_identifier().bytes().size() : 0U);
    total += 4U;  // entry count
    for (const auto& e : archive.entries()) {
        total += 4U + e.identifier.bytes().size();
        total += 4U + e.type_object_bytes.size();
    }
    return total;
}

Result<DecodedTypeArchive> validate_and_decode_archive(
    const TypeArchive& archive, const ExtensionResourcePolicy& limits) {
    auto pol_ok = validate_extension_resource_policy(limits);
    if (!pol_ok) return Result<DecodedTypeArchive>::failure(pol_ok.error());

    if (!archive.valid()) {
        return Result<DecodedTypeArchive>::failure(
            Error(ErrorCode::InvalidArgument, "TypeArchive is invalid"));
    }
    if (archive.format_major() != 1 || archive.format_minor() != 0) {
        return Result<DecodedTypeArchive>::failure(
            Error(ErrorCode::Unsupported, "Unsupported TypeArchive format version"));
    }
    if (archive.codec() != TypeArchiveCodec::FastDds2CompatDdsCdrLe) {
        return Result<DecodedTypeArchive>::failure(
            Error(ErrorCode::Unsupported, "Unsupported TypeArchive codec"));
    }
    const std::size_t est_size = estimate_archive_encoded_bytes(archive);
    if (est_size > limits.max_type_archive_bytes) {
        return Result<DecodedTypeArchive>::failure(
            Error(ErrorCode::ResourceExhausted, "TypeArchive exceeds max_type_archive_bytes"));
    }
    const auto& entries = archive.entries();
    if (entries.empty()) {
        return Result<DecodedTypeArchive>::failure(
            Error(ErrorCode::ProtocolFault, "TypeArchive has no entries"));
    }
    if (entries.size() > limits.max_type_archive_entries) {
        return Result<DecodedTypeArchive>::failure(
            Error(ErrorCode::ResourceExhausted, "TypeArchive exceeds max_type_archive_entries"));
    }

    const auto& root = archive.root_identity();
    if (!root.valid() || root.wire_type_name().empty() || !root.complete_identifier().valid()) {
        return Result<DecodedTypeArchive>::failure(Error(
            ErrorCode::InvalidArgument,
            "TypeArchive root_identity must contain a valid wire_type_name and Complete identifier"));
    }

    DecodedTypeArchive out;
    out.root_identity = root;

    auto root_cid = decode_type_identifier_compat(root.complete_identifier().bytes(), limits);
    if (!root_cid) return Result<DecodedTypeArchive>::failure(root_cid.error());
    if (root_cid.value()._d() != xt::EK_COMPLETE) {
        return Result<DecodedTypeArchive>::failure(Error(
            ErrorCode::ProtocolFault, "TypeArchive root complete_identifier is not EK_COMPLETE"));
    }
    out.complete_id = root_cid.value();

    if (root.minimal_identifier().valid()) {
        auto root_mid = decode_type_identifier_compat(root.minimal_identifier().bytes(), limits);
        if (!root_mid) return Result<DecodedTypeArchive>::failure(root_mid.error());
        if (root_mid.value()._d() != xt::EK_MINIMAL) {
            return Result<DecodedTypeArchive>::failure(Error(
                ErrorCode::ProtocolFault, "TypeArchive root minimal_identifier is not EK_MINIMAL"));
        }
        out.minimal_id = root_mid.value();
    }

    std::vector<std::uint8_t> prev_key;
    for (std::size_t i = 0; i < entries.size(); ++i) {
        const auto& e = entries[i];
        if (!e.identifier.valid() || e.type_object_bytes.empty()) {
            return Result<DecodedTypeArchive>::failure(
                Error(ErrorCode::ProtocolFault, "TypeArchive entry is empty or invalid"));
        }
        std::vector<std::uint8_t> key(
            e.identifier.bytes().data(), e.identifier.bytes().data() + e.identifier.bytes().size());
        if (i > 0 && !(prev_key < key)) {
            return Result<DecodedTypeArchive>::failure(Error(
                ErrorCode::ProtocolFault,
                "TypeArchive entries are not strictly sorted or contain duplicates"));
        }
        prev_key = key;

        auto dec_id = decode_type_identifier_compat(e.identifier.bytes(), limits);
        if (!dec_id) return Result<DecodedTypeArchive>::failure(dec_id.error());
        if (!is_hashed_id(dec_id.value())) {
            return Result<DecodedTypeArchive>::failure(Error(
                ErrorCode::ProtocolFault,
                "TypeArchive entry identifier must be hashed (EK_COMPLETE or EK_MINIMAL)"));
        }
        auto dec_obj = decode_type_object_compat(
            ByteView(e.type_object_bytes.data(), e.type_object_bytes.size()), limits);
        if (!dec_obj) return Result<DecodedTypeArchive>::failure(dec_obj.error());

        if (dec_id.value()._d() != dec_obj.value()._d()) {
            return Result<DecodedTypeArchive>::failure(Error(
                ErrorCode::ProtocolFault,
                "TypeArchive entry identifier/object equivalence kind mismatch"));
        }

        // Verify 14-byte MD5 equivalence hash against canonical object bytes.
        auto md5 = compute_md5(e.type_object_bytes.data(), e.type_object_bytes.size());
        if (!md5) return Result<DecodedTypeArchive>::failure(md5.error());
        if (std::memcmp(md5.value().data(), dec_id.value().equivalence_hash(), 14) != 0) {
            return Result<DecodedTypeArchive>::failure(Error(
                ErrorCode::ProtocolFault,
                "TypeArchive entry equivalence hash does not match TypeObject bytes"));
        }

        out.total_object_bytes += e.type_object_bytes.size();
        out.identifiers.emplace(key, std::move(dec_id.value()));
        out.objects.emplace(key, std::move(dec_obj.value()));
        out.raw_objects.emplace(std::move(key), e.type_object_bytes);
    }

    // Walk full topological closure from root Complete (and Minimal if present).
    std::set<std::vector<std::uint8_t>> active;
    std::set<std::vector<std::uint8_t>> done;
    std::size_t edge_count = 0;
    const std::size_t max_edges = std::max<std::size_t>(limits.max_type_dependencies_per_root * 8U, 64U);

    std::function<Result<void>(const xt::TypeIdentifier&, std::size_t)> walk =
        [&](const xt::TypeIdentifier& id, std::size_t depth) -> Result<void> {
        if (depth > limits.max_dynamic_value_depth) {
            return Result<void>::failure(Error(
                ErrorCode::ResourceExhausted, "TypeArchive dependency depth exceeds policy"));
        }
        if (++edge_count > max_edges) {
            return Result<void>::failure(Error(
                ErrorCode::ResourceExhausted, "TypeArchive dependency graph exceeds edge budget"));
        }
        if (!is_hashed_id(id)) {
            std::vector<xt::TypeIdentifier> children;
            auto r = visit_inline_edges(id, [&](const xt::TypeIdentifier& c) { children.push_back(c); });
            if (!r) return r;
            for (const auto& c : children) {
                auto cr = walk(c, depth + 1);
                if (!cr) return cr;
            }
            return Result<void>::success();
        }
        auto key_res = encode_type_identifier_compat(id, limits.max_type_identifier_bytes);
        if (!key_res) return Result<void>::failure(key_res.error());
        const auto& key = key_res.value();
        if (done.count(key) != 0) return Result<void>::success();
        if (!active.insert(key).second) {
            return Result<void>::failure(
                Error(ErrorCode::ProtocolFault, "TypeArchive contains cyclic dependency without SCC"));
        }
        auto it = out.objects.find(key);
        if (it == out.objects.end()) {
            return Result<void>::failure(
                Error(ErrorCode::ProtocolFault, "TypeArchive is missing a required dependency"));
        }
        if (done.size() + active.size() > limits.max_type_dependencies_per_root + 2U) {
            return Result<void>::failure(Error(
                ErrorCode::ResourceExhausted,
                "TypeArchive dependencies exceed max_type_dependencies_per_root"));
        }
        std::vector<xt::TypeIdentifier> children;
        if (!visit_object_edges(it->second, [&](const xt::TypeIdentifier& c) { children.push_back(c); })) {
            return Result<void>::failure(
                Error(ErrorCode::ProtocolFault, "TypeArchive contains unsupported TypeObject kind"));
        }
        for (const auto& c : children) {
            auto cr = walk(c, depth + 1);
            if (!cr) return cr;
        }
        active.erase(key);
        done.insert(key);
        out.topological_order.push_back(key);
        return Result<void>::success();
    };

    if (out.minimal_id.has_value()) {
        auto mr = walk(*out.minimal_id, 0);
        if (!mr) return Result<DecodedTypeArchive>::failure(mr.error());
    }
    auto cr = walk(out.complete_id, 0);
    if (!cr) return Result<DecodedTypeArchive>::failure(cr.error());

    if (done.size() != out.objects.size()) {
        return Result<DecodedTypeArchive>::failure(Error(
            ErrorCode::ProtocolFault,
            "TypeArchive contains unreachable entries outside root dependency closure"));
    }

    // If both Minimal and Complete are present, verify structural pairing consistency.
    if (out.minimal_id.has_value()) {
        std::set<std::pair<std::vector<std::uint8_t>, std::vector<std::uint8_t>>> seen_pairs;
        std::function<Result<void>(const xt::TypeIdentifier&, const xt::TypeIdentifier&, std::size_t)>
            pair = [&](const xt::TypeIdentifier& m, const xt::TypeIdentifier& c,
                       std::size_t depth) -> Result<void> {
            if (depth > limits.max_dynamic_value_depth) {
                return Result<void>::failure(
                    Error(ErrorCode::ResourceExhausted, "Minimal/Complete pairing depth exceeded"));
            }
            auto mk_res = encode_type_identifier_compat(m, limits.max_type_identifier_bytes);
            auto ck_res = encode_type_identifier_compat(c, limits.max_type_identifier_bytes);
            if (!mk_res || !ck_res) {
                return Result<void>::failure(Error(ErrorCode::ProtocolFault, "Pairing key encode failed"));
            }
            const auto& mk = mk_res.value();
            const auto& ck = ck_res.value();
            if (!seen_pairs.emplace(mk, ck).second) return Result<void>::success();

            if (mk != ck) {
                auto [it, inserted] = out.complete_to_minimal.emplace(ck, m);
                if (!inserted) {
                    auto prev_mk = encode_type_identifier_compat(
                        it->second, limits.max_type_identifier_bytes);
                    if (!prev_mk || prev_mk.value() != mk) {
                        return Result<void>::failure(Error(
                            ErrorCode::TypeMismatch,
                            "Ambiguous Minimal/Complete structural pairing in TypeArchive"));
                    }
                }
            }

            if (is_hashed_id(m) && is_hashed_id(c)) {
                const auto& mo = out.objects.at(mk);
                const auto& co = out.objects.at(ck);
                if (object_type_kind(mo) != object_type_kind(co)) {
                    if (object_type_kind(co) == xt::TK_ALIAS) {
                        return pair(m, co.complete().alias_type().body().common().related_type(),
                                    depth + 1);
                    }
                    return Result<void>::failure(Error(
                        ErrorCode::TypeMismatch,
                        "Minimal/Complete root or dependency kinds disagree in TypeArchive"));
                }
                std::vector<xt::TypeIdentifier> me;
                std::vector<xt::TypeIdentifier> ce;
                visit_common_edges(mo.minimal(), [&](const xt::TypeIdentifier& x) { me.push_back(x); });
                visit_common_edges(co.complete(), [&](const xt::TypeIdentifier& x) { ce.push_back(x); });
                if (me.size() != ce.size()) {
                    return Result<void>::failure(Error(
                        ErrorCode::TypeMismatch,
                        "Minimal/Complete dependency edge counts disagree in TypeArchive"));
                }
                for (std::size_t i = 0; i < me.size(); ++i) {
                    auto pr = pair(me[i], ce[i], depth + 1);
                    if (!pr) return pr;
                }
                return Result<void>::success();
            }
            if (!is_hashed_id(m) && !is_hashed_id(c)) {
                std::vector<xt::TypeIdentifier> me;
                std::vector<xt::TypeIdentifier> ce;
                auto r1 = visit_inline_edges(m, [&](const xt::TypeIdentifier& x) { me.push_back(x); });
                auto r2 = visit_inline_edges(c, [&](const xt::TypeIdentifier& x) { ce.push_back(x); });
                if (!r1) return r1;
                if (!r2) return r2;
                if (me.size() != ce.size()) {
                    return Result<void>::failure(Error(
                        ErrorCode::TypeMismatch,
                        "Minimal/Complete inline edge counts disagree in TypeArchive"));
                }
                for (std::size_t i = 0; i < me.size(); ++i) {
                    auto pr = pair(me[i], ce[i], depth + 1);
                    if (!pr) return pr;
                }
                return Result<void>::success();
            }
            return Result<void>::failure(Error(
                ErrorCode::TypeMismatch, "Minimal/Complete hash vs inline mismatch in TypeArchive"));
        };
        auto pr = pair(*out.minimal_id, out.complete_id, 0);
        if (!pr) return Result<DecodedTypeArchive>::failure(pr.error());
    }

    return Result<DecodedTypeArchive>::success(std::move(out));
}

Result<TypeArchive> export_runtime_type_archive(const RuntimeType& type) {
    if (!detail::RuntimeTypeAccess::valid(type)) {
        return Result<TypeArchive>::failure(
            Error(ErrorCode::InvalidState, "RuntimeType is invalid"));
    }
    const auto& rt = detail::RuntimeTypeAccess::runtime(type);
    const ExtensionResourcePolicy policy = rt ? rt->policy() : ExtensionResourcePolicy{};
    const auto& id = type.identity();
    const auto& root_complete_obj = detail::RuntimeTypeAccess::complete_object(type);
    if (root_complete_obj._d() != xt::EK_COMPLETE || !id.complete_identifier().valid()) {
        return Result<TypeArchive>::failure(Error(
            ErrorCode::InvalidState, "RuntimeType lacks a Complete TypeObject for archive export"));
    }

    auto root_cid_res = decode_type_identifier_compat(id.complete_identifier().bytes(), policy);
    if (!root_cid_res) return Result<TypeArchive>::failure(root_cid_res.error());
    const xt::TypeIdentifier root_cid = root_cid_res.value();

    // Verify root complete object hash matches root_cid.
    auto root_obj_bytes_res = encode_type_object_compat(root_complete_obj, policy.max_type_object_bytes);
    if (!root_obj_bytes_res) return Result<TypeArchive>::failure(root_obj_bytes_res.error());

    auto* tof = xt::TypeObjectFactory::get_instance();
    std::map<std::vector<std::uint8_t>, std::vector<std::uint8_t>> collected;
    std::set<std::vector<std::uint8_t>> active;
    std::size_t edge_count = 0;
    const std::size_t max_edges =
        std::max<std::size_t>(policy.max_type_dependencies_per_root * 8U, 64U);

    auto root_cid_key_res = encode_type_identifier_compat(root_cid, policy.max_type_identifier_bytes);
    if (!root_cid_key_res) return Result<TypeArchive>::failure(root_cid_key_res.error());

    std::function<Result<void>(const xt::TypeIdentifier&, const xt::TypeObject*, std::size_t)>
        capture = [&](const xt::TypeIdentifier& cur_id, const xt::TypeObject* hint_obj,
                      std::size_t depth) -> Result<void> {
        if (depth > policy.max_dynamic_value_depth) {
            return Result<void>::failure(Error(
                ErrorCode::ResourceExhausted, "TypeArchive export depth exceeds policy"));
        }
        if (++edge_count > max_edges) {
            return Result<void>::failure(Error(
                ErrorCode::ResourceExhausted, "TypeArchive export exceeds edge budget"));
        }
        if (!is_hashed_id(cur_id)) {
            std::vector<xt::TypeIdentifier> children;
            auto r = visit_inline_edges(cur_id, [&](const xt::TypeIdentifier& c) { children.push_back(c); });
            if (!r) return r;
            for (const auto& c : children) {
                auto cr = capture(c, nullptr, depth + 1);
                if (!cr) return cr;
            }
            return Result<void>::success();
        }
        auto key_res = encode_type_identifier_compat(cur_id, policy.max_type_identifier_bytes);
        if (!key_res) return Result<void>::failure(key_res.error());
        const auto& key = key_res.value();
        if (collected.count(key) != 0) return Result<void>::success();
        if (!active.insert(key).second) {
            return Result<void>::failure(Error(
                ErrorCode::ProtocolFault, "TypeArchive export encountered cyclic type without SCC"));
        }
        if (collected.size() >= policy.max_type_archive_entries) {
            return Result<void>::failure(Error(
                ErrorCode::ResourceExhausted, "TypeArchive export exceeds max_type_archive_entries"));
        }
        const xt::TypeObject* obj = hint_obj ? hint_obj : tof->get_type_object(&cur_id);
        if (!obj) {
            return Result<void>::failure(Error(
                ErrorCode::NotFound, "Missing TypeObject dependency during TypeArchive export"));
        }
        auto obj_bytes = encode_type_object_compat(*obj, policy.max_type_object_bytes);
        if (!obj_bytes) return Result<void>::failure(obj_bytes.error());
        auto md5 = compute_md5(obj_bytes.value().data(), obj_bytes.value().size());
        if (!md5) return Result<void>::failure(md5.error());
        if (std::memcmp(md5.value().data(), cur_id.equivalence_hash(), 14) != 0) {
            return Result<void>::failure(Error(
                ErrorCode::ProtocolFault,
                "RuntimeType TypeObject bytes do not match TypeIdentifier equivalence hash"));
        }
        std::vector<xt::TypeIdentifier> children;
        if (!visit_object_edges(*obj, [&](const xt::TypeIdentifier& c) { children.push_back(c); })) {
            return Result<void>::failure(Error(
                ErrorCode::Unsupported, "Unsupported TypeObject kind during archive export"));
        }
        for (const auto& c : children) {
            auto cr = capture(c, nullptr, depth + 1);
            if (!cr) return cr;
        }
        active.erase(key);
        collected.emplace(key, std::move(obj_bytes.value()));
        return Result<void>::success();
    };

    auto cap_c = capture(root_cid, &root_complete_obj, 0);
    if (!cap_c) return Result<TypeArchive>::failure(cap_c.error());

    // Include Minimal closure if present in TypeIdentity AND resolvable in TypeObjectFactory.
    std::vector<std::uint8_t> minimal_bytes;
    if (id.minimal_identifier().valid()) {
        auto mid_res = decode_type_identifier_compat(id.minimal_identifier().bytes(), policy);
        if (mid_res && tof->get_type_object(&mid_res.value()) != nullptr) {
            auto cap_m = capture(mid_res.value(), nullptr, 0);
            if (cap_m) {
                minimal_bytes.assign(
                    id.minimal_identifier().bytes().data(),
                    id.minimal_identifier().bytes().data() + id.minimal_identifier().bytes().size());
            }
        }
    }

    std::vector<std::uint8_t> complete_bytes(
        id.complete_identifier().bytes().data(),
        id.complete_identifier().bytes().data() + id.complete_identifier().bytes().size());
    TypeIdentity export_root = TypeIdentityAccess::create(
        std::string(id.wire_type_name()), std::move(minimal_bytes), std::move(complete_bytes));

    std::vector<TypeArchiveEntry> entries;
    entries.reserve(collected.size());
    std::size_t total_entry_bytes = 0;
    for (auto& kv : collected) {
        total_entry_bytes += kv.first.size() + kv.second.size();
        entries.push_back(TypeArchiveEntry{
            detail::TypeIdentityAccess::create_identifier(kv.first), std::move(kv.second)});
    }

    BudgetPool::Lease lease;
    if (rt) {
        auto lres = BudgetPool::reserve(rt->archive_pool(), total_entry_bytes);
        if (!lres) return Result<TypeArchive>::failure(lres.error());
        lease = std::move(lres.value());
    }

    TypeArchive archive = detail::TypeArchiveAccess::create(
        1, 0, TypeArchiveCodec::FastDds2CompatDdsCdrLe, std::move(export_root), std::move(entries),
        std::move(lease));

    // Self-validate against policy before returning.
    auto check = validate_and_decode_archive(archive, policy);
    if (!check) {
        if (rt) rt->note_archive_reject();
        return Result<TypeArchive>::failure(check.error());
    }
    if (rt) {
        rt->note_archive_export_bytes(estimate_archive_encoded_bytes(archive));
    }
    return Result<TypeArchive>::success(std::move(archive));
}

}  // namespace dmw::impl
