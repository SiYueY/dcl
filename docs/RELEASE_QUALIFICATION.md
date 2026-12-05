# DCL release qualification

> **Current stock-SDK transition: OPEN.** The prior controlled-SDK qualification applies only to the historical commit fd456a8, not the current implementation. G-NR and G-TA are retired product contracts. G-NATIVE, simplified G-MCAP, G-API and G-REL require new evidence. No claim of arbitrary DDS network, all historical patch versions, arm64 or final release qualification.

Current evidence and work-package status: [00 · Project Status](https://app.notion.com/p/41cda2b2a80f81318a3ce1995f1c3ec9), [01 · Implementation Plan](https://app.notion.com/p/426da2b2a80f815a898adf193c167fa6). The [historical controlled-SDK report](https://github.com/SiYueY/dcl/blob/fd456a8f7f4769566b0fad0c0428a5dc7e8e7788/docs/RELEASE_QUALIFICATION.md) is retained in Git, not an active acceptance baseline.

## Stock-SDK boundary

- Use the official Fast DDS and Fast CDR supplied by the target ROS distribution. Build each distribution's dependency closure independently.
- No downstream Fast DDS patch, custom SDK, private DCL native hook, or custom payload pool.
- Unkeyed Typed/ROS communication is the core. Automatic type metadata filling and active TypeLookup are disabled. Explicit provider metadata is not silently discarded. Native remote TypeLookup and cold archive import are not admitted.
- Native history count/QoS limits and DCL-owned payload checks do not imply native byte/RSS bounds.
- Remaining native discovery and listener defects, legacy extension/API cleanup, version range and target hardware qualification remain open.

Use the stock verification runner to compile and test core paths. It is not a substitute for the full release matrix.
