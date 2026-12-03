"""DCLPY Contract Closure Verification Suite (C3 + C4 + C6).

Verifies exact runtime parity against the frozen canonical `.pyi` stubs (191 symbols in
`__init__.pyi` + all 18 submodules) and tests every closed P0/P1 client library contract.
"""
from __future__ import annotations

import ast
import importlib
import pathlib
import threading
import time

import pytest

import dclpy
from dclpy import (
    AsyncParametersClient,
    BusyError,
    ClockType,
    Context,
    DeploymentOptions,
    DurabilityKind,
    EventType,
    HistoryKind,
    HistoryPolicy,
    InvalidStateError,
    LocatorKey,
    LocatorKind,
    Logger,
    NativeResourceLimits,
    Parameter,
    ParameterDescriptor,
    Qos,
    QosCompatibility,
    QosDuration,
    ReliabilityKind,
    ResourceCounter,
    ResourcePolicy,
    RuntimeMode,
    SetParameterResult,
    SingleThreadedExecutor,
    TimePoint,
    TransportPolicy,
    check_qos_compatibility,
)


def test_frozen_pyi_exact_all_and_submodule_parity():
    pkg_dir = pathlib.Path(dclpy.__file__).resolve().parent
    init_pyi = pkg_dir / "__init__.pyi"
    assert init_pyi.is_file(), "Canonical __init__.pyi must be installed with dclpy"

    tree = ast.parse(init_pyi.read_text(encoding="utf-8"))
    oracle_all: list[str] = []
    for node in tree.body:
        if isinstance(node, ast.Assign):
            for t in node.targets:
                if isinstance(t, ast.Name) and t.id == "__all__":
                    oracle_all = [e.value for e in node.value.elts if isinstance(e, ast.Constant)]
    assert len(oracle_all) == 191
    assert set(dclpy.__all__) == set(oracle_all)
    missing_runtime = [name for name in oracle_all if not hasattr(dclpy, name)]
    assert missing_runtime == [], f"Missing runtime symbols on dclpy: {missing_runtime}"

    # Verify all 18 submodule .pyi files correspond to importable runtime submodules
    pyi_submodules = sorted(p.stem for p in pkg_dir.glob("*.pyi") if p.stem != "__init__")
    assert len(pyi_submodules) == 18
    for sub in pyi_submodules:
        mod = importlib.import_module(f"dclpy.{sub}")
        sub_tree = ast.parse((pkg_dir / f"{sub}.pyi").read_text(encoding="utf-8"))
        for stmt in sub_tree.body:
            if isinstance(stmt, ast.ImportFrom) and stmt.module:
                for alias in stmt.names:
                    exported = alias.asname or alias.name
                    assert hasattr(mod, exported), f"dclpy.{sub} missing re-exported symbol {exported}"
            elif isinstance(stmt, (ast.ClassDef, ast.FunctionDef)):
                assert hasattr(mod, stmt.name), f"dclpy.{sub} missing symbol {stmt.name}"

    assert dclpy.build_info()["dclpy_version"] == "1.0.0"


def test_top_level_application_lifecycle():
    assert not dclpy.ok()
    dclpy.init(domain_id=184)
    try:
        assert dclpy.ok()
        node = dclpy.create_node(
            "app_top_node",
            "/demo",
            parameter_overrides=[Parameter("gain", 9)],
        )
        assert node.get_fully_qualified_name() == "/demo/app_top_node"
        assert node.executor is not None
        assert node.declare_parameter("gain", 1).value == 9

        fired = []
        guard = node.create_guard_condition(lambda: fired.append(True))
        guard.trigger()
        assert dclpy.spin_once(node, timeout_sec=1.0)
        assert fired == [True]
        guard.close()
    finally:
        dclpy.shutdown(timeout=5.0)
    assert not dclpy.ok()


def test_context_options_resource_usage_and_qos_compatibility():
    dep = DeploymentOptions()
    dep.transport = TransportPolicy.UDPV4
    limits = NativeResourceLimits()
    limits.max_samples = 2048
    policy = ResourcePolicy(max_lookup_jobs=8)

    with Context(
        domain_id=185,
        runtime_mode=RuntimeMode.DDS,
        deployment=dep,
        native_limits=limits,
        resource_policy=policy,
    ) as ctx:
        assert not ctx.is_shutdown()
        eff = ctx.effective_deployment()
        assert eff.native_limits.max_samples == 2048

        usage = ctx.resource_usage()
        expected_keys = {
            "io_tickets",
            "pending_operations",
            "owned_payload_bytes",
            "goal_storage_bytes",
            "await_bridges",
            "future_callbacks",
            "tombstones",
            "early_responses",
            "goal_records",
            "lookup_jobs",
            "callback_tasks",
            "service_tasks",
            "execute_tasks",
        }
        assert set(usage.keys()) == expected_keys
        for counter in usage.values():
            assert isinstance(counter, ResourceCounter)

        # Frozen Qos & check_qos_compatibility
        q_off = Qos.keep_last(10)
        q_off.set_reliability(ReliabilityKind.BEST_EFFORT)
        q_req = Qos.ros2_default()
        q_req.set_reliability(ReliabilityKind.RELIABLE)
        compat = check_qos_compatibility(q_off, q_req)
        assert compat.compatibility == QosCompatibility.INCOMPATIBLE

        q_ok = Qos.keep_last(5)
        q_ok.set_reliability(ReliabilityKind.RELIABLE)
        q_ok.set_durability(DurabilityKind.VOLATILE)
        q_ok.set_liveliness(dclpy.LivelinessKind.AUTOMATIC)
        q_ok.set_deadline(QosDuration.infinite())
        q_ok.set_lifespan(QosDuration.infinite())
        q_ok.set_liveliness_lease_duration(QosDuration.infinite())
        q_req_explicit = Qos.keep_last(5)
        q_req_explicit.set_reliability(ReliabilityKind.RELIABLE)
        q_req_explicit.set_durability(DurabilityKind.VOLATILE)
        q_req_explicit.set_liveliness(dclpy.LivelinessKind.AUTOMATIC)
        q_req_explicit.set_deadline(QosDuration.infinite())
        q_req_explicit.set_lifespan(QosDuration.infinite())
        q_req_explicit.set_liveliness_lease_duration(QosDuration.infinite())
        assert q_ok.history().depth == 5
        assert check_qos_compatibility(q_ok, q_req_explicit).compatibility == QosCompatibility.COMPATIBLE

        # LocatorKey check
        loc = LocatorKey.create(LocatorKind.UDPV4, b"\x00" * 12 + bytes([127, 0, 0, 1]), 7400)
        assert loc.kind == LocatorKind.UDPV4
        assert loc.port == 7400
    assert ctx.is_shutdown()


def test_node_logger_clock_time_jump_guard_and_wall_timer():
    with Context(domain_id=186, runtime_mode=RuntimeMode.DDS) as ctx:
        node = ctx.create_node("entity_node", "/c3")
        exec_ = SingleThreadedExecutor(ctx)
        exec_.add_node(node)

        logger = node.get_logger()
        assert isinstance(logger, Logger)
        logger.set_level(20)
        logger.info("contract closure log smoke")

        # Node ROS clock + TimeJumpEvent
        clk = node.get_clock()
        tje = node.create_time_jump_event()
        clk.enable_ros_time_override(True)
        clk.set_ros_time(TimePoint(1_500_000_000, clock_type=ClockType.ROS))
        assert clk.ros_time_override_enabled()
        assert clk.now().nanoseconds == 1_500_000_000
        jump = tje.take()
        assert jump is not None

        # Wall timer
        ticks = []
        timer = node.create_wall_timer(0.02, lambda: ticks.append(1))
        deadline = time.monotonic() + 2.0
        while not ticks and time.monotonic() < deadline:
            exec_.spin_once(timeout_sec=0.05)
        assert len(ticks) >= 1
        assert timer.time_until_next_call() >= 0
        timer.close()
        tje.close()
        exec_.shutdown(timeout=5.0)


def test_parameter_mutation_coordinator_and_auto_services():
    from rcl_interfaces_dclpy.msg import ParameterEvent
    from std_msgs_dclpy.msg import String

    with Context(domain_id=187, runtime_mode=RuntimeMode.ROS2) as ctx:
        srv_node = ctx.create_node("py_param_srv", "/c3")
        cli_node = ctx.create_node("py_param_cli", "/c3")
        exec_ = SingleThreadedExecutor(ctx)
        exec_.add_node(srv_node)
        exec_.add_node(cli_node)

        # Publisher / Subscription new frozen methods + with_message_info + create_event
        received_with_info = []
        sub = cli_node.create_subscription(
            String,
            "/c3_info_topic",
            lambda m, info: received_with_info.append((m.data, info)),
            Qos.keep_last(10),
            with_message_info=True,
        )
        pub = srv_node.create_publisher(String, "/c3_info_topic", Qos.keep_last(10))
        assert isinstance(pub.actual_qos(), Qos)
        assert isinstance(sub.actual_qos(), Qos)
        pub_ev = pub.create_event(EventType.OFFERED_INCOMPATIBLE_QOS, lambda _e: None)
        sub_ev = sub.create_event(EventType.REQUESTED_INCOMPATIBLE_QOS, lambda _e: None)
        with pytest.raises(InvalidStateError):
            pub.assert_liveliness()
        manual_qos = Qos.keep_last(4)
        manual_qos.set_liveliness(dclpy.LivelinessKind.MANUAL_BY_TOPIC)
        manual_pub = srv_node.create_publisher(String, "/c3_manual_liv", manual_qos)
        manual_pub.assert_liveliness()
        manual_pub.close()
        deadline = time.monotonic() + 3.0
        while pub.matched_subscriber_count() == 0 and time.monotonic() < deadline:
            exec_.spin_once(timeout_sec=0.02)
        assert pub.matched_subscriber_count() >= 1
        assert sub.matched_publisher_count() >= 1
        pub.publish(String(data="with_info_payload"))
        assert pub.wait_for_all_acked(1.0)
        deadline = time.monotonic() + 2.0
        while not received_with_info and time.monotonic() < deadline:
            exec_.spin_once(timeout_sec=0.02)
        assert len(received_with_info) == 1
        assert received_with_info[0][0] == "with_info_payload"
        assert received_with_info[0][1].writer_gid is not None
        pub_ev.close()
        sub_ev.close()
        pub.close()
        sub.close()

        # Subscribe to /parameter_events
        events = []
        ev_sub = cli_node.create_subscription(
            ParameterEvent,
            "/parameter_events",
            lambda ev: events.append(ev) if ev.node == "/c3/py_param_srv" else None,
            Qos.ros2_parameter_events(),
        )
        deadline = time.monotonic() + 2.0
        while ev_sub.matched_publisher_count() == 0 and time.monotonic() < deadline:
            exec_.spin_once(timeout_sec=0.02)

        desc = ParameterDescriptor()
        desc.description = "rate hz"
        srv_node.declare_parameter("rate", 50, desc)
        assert srv_node.describe_parameters(["rate"])[0].description == "rate hz"

        # 1. on_set rejection + recursive mutation -> InvalidStateError
        recursive_err = []

        def on_set_cb(params):
            try:
                srv_node.set_parameters([Parameter("rate", 99)])
            except InvalidStateError as exc:
                recursive_err.append(exc)
            for p in params:
                if p.name == "rate" and p.value < 0:
                    return SetParameterResult(False, "negative forbidden")
            return SetParameterResult(True, "")

        on_h = srv_node.add_on_set_parameters_callback(on_set_cb)
        rej = srv_node.set_parameters_atomically([Parameter("rate", -1)])
        assert not rej.successful and "negative" in rej.reason
        assert len(recursive_err) == 1
        on_h.close()

        # 2. Concurrent mutation from another thread -> BusyError
        entered = threading.Event()
        release = threading.Event()

        def blocking_on_set(_params):
            entered.set()
            release.wait(timeout=5.0)
            return SetParameterResult(True, "")

        bh = srv_node.add_on_set_parameters_callback(blocking_on_set)
        t_res = []

        def worker():
            t_res.append(srv_node.set_parameters_atomically([Parameter("rate", 75)]))

        t = threading.Thread(target=worker)
        t.start()
        assert entered.wait(timeout=2.0)
        with pytest.raises(BusyError):
            srv_node.set_parameters_atomically([Parameter("rate", 80)])
        release.set()
        t.join(timeout=2.0)
        assert t_res and t_res[0].successful
        bh.close()

        # 3. Remote AsyncParametersClient against auto-enabled parameter services
        pcli = AsyncParametersClient(cli_node, "/c3/py_param_srv")
        assert pcli.wait_for_service(timeout_sec=5.0)
        get_fut = pcli.get_parameters(["rate"])
        assert exec_.spin_until_future_complete(get_fut, timeout_sec=5.0)
        assert get_fut.result().values[0].integer_value == 75

        set_fut = pcli.set_parameters([Parameter("rate", 120)])
        assert exec_.spin_until_future_complete(set_fut, timeout_sec=5.0)
        assert set_fut.result().results[0].successful
        assert srv_node.get_parameter("rate").value == 120

        # Confirm /parameter_events received
        deadline = time.monotonic() + 2.0
        while not events and time.monotonic() < deadline:
            exec_.spin_once(timeout_sec=0.02)
        assert any(ev.changed_parameters for ev in events)

        pcli.close()
        ev_sub.close()
        exec_.shutdown(timeout=5.0)
