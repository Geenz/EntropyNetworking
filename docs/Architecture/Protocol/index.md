---
title: Overview
sidebar:
  order: 1
---

# Protocol Layer Overview

The Protocol Layer defines the format of data transmitted between Entropy applications. It handles message serialization, schema validation, and compatibility negotiation.

## Wire Format: Cap'n Proto

EntropyNetworking uses Cap’n Proto for its wire format. A generated reader can access fields directly in an aligned receive buffer. The reader and any views into the payload are valid for the lifetime of the owning frame. Retained state or an audience-specific projection can require a copy.

The built-in operation declarations live in `src/Networking/Protocol/Definition/`. At build time the platform wire generator reads their reflection metadata and produces the Cap’n Proto types and stable operation IDs used by Canvas, Portal, and the SDK. `PlatformMessage` checks the frame marker, version, and operation ID before exposing the typed body.

Paired Canvases use a separate generated session envelope for admission, direct state snapshots, and subscription traffic. The session codec checks the envelope before passing a borrowed payload to the admitted app contract. A subscription renewal requests the current authorized baseline, allowing a receiver to recover a missed update.
| Family | Examples |
| --- | --- |
| Connection | Handshake, Heartbeat |
| Scene | EntityCreated, PropertyUpdateBatch, ComponentAdded |
| Assets | AssetAdvertiseRequest, AssetFetchRequest, AssetResolveRequest |

## Channels

The protocol utilizes two distinct transmission channels provided by the Transport Layer:

### 1. Reliable Channel (Ordered, Guaranteed)
*   **Used for**: `EntityCreated`, `AssetUpload`, `Handshake`, `RpcCalls`.
*   **Behavior**: Messages arrive in order; lost messages are retransmitted.

### 2. Unreliable Channel (Unordered, Best Effort)
*   **Used for**: `PropertyUpdate` (e.g., position/rotation updates).
*   **Behavior**: Messages may be dropped or arrive out of order. This is preferred for high-frequency data where the latest value is the only one that matters.
