#ifndef DMW_IMPL__DYNAMIC_VALUE_ACCESS_HPP_
#define DMW_IMPL__DYNAMIC_VALUE_ACCESS_HPP_

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "dmw/dynamic_value.hpp"
#include "impl/extension_runtime.hpp"
#include "impl/type_model.hpp"

namespace dmw::impl {

struct DynamicNode {
    std::shared_ptr<const TypeModel> model;
    bool bool_val{false};
    std::int64_t int_val{0};
    std::uint64_t uint_val{0};
    double double_val{0.0};
    std::string str_val;
    std::vector<DynamicNode> children;
};

std::size_t estimate_dynamic_node_bytes(const DynamicNode& node) noexcept;

Result<DynamicNode> make_default_dynamic_node(
    const std::shared_ptr<const TypeModel>& model, std::size_t depth, std::size_t max_depth,
    std::size_t max_seq_elements, std::size_t max_bytes, std::size_t& running_bytes);

}  // namespace dmw::impl

namespace dmw::detail {

class DynamicValueAccess {
public:
    static Result<DynamicValue> create(
        TypeIdentity root_identity,
        dmw::impl::DynamicNode node,
        const std::shared_ptr<dmw::impl::ExtensionRuntime>& runtime);

    static const dmw::impl::DynamicNode* root_node(const DynamicValue& value) noexcept;
};

}  // namespace dmw::detail

#endif  // DMW_IMPL__DYNAMIC_VALUE_ACCESS_HPP_
