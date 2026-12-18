# Platform Configurations

## Overview

Platform configurations are a special category of entity-manager configurations
used to detect a **platform** (as opposed to a single entity) by detecting 2 or
more entities.

**Key Characteristics**:

1. Platform configurations detect 2 or more entities to identify a platform
2. They use `"Type": "Platform"` with an `Exposes` array; `"Type": "Platform"`
   routes validation to the platform schema (EMPlatformConfig)
3. They are validated at build time against the schema in `schemas/global.json`
   (EMPlatformConfig), which references `schemas/platform_schemas/`

They allow exposing configuration that can't be described against a single
entity. One example is configuration for MCTP over USB networks, which can
involve multiple USB hubs across entities.

## Location

Platform-specific configurations are stored in:

```text
configurations/platform/<vendor>/
```

## Schemas

Platform config schemas live under `schemas/platform/`:

## Associating a platform exposes record with a board

A platform `Exposes` record (for example an `MCTPUSBDevice`) names the board
inventory object its device is on in `Board`. Consumers use it to find the
configuration that board exposes for the device, and to associate the resulting
sensors with the correct board or chassis. Because the board must already exist
for this to resolve, it is expected as a `FOUND(...)` precondition, either in
the platform `Probe` or in the record's own `Probe`.

## Probing a platform exposes record

A platform `Exposes` record can have a `Probe` of its own, with the same syntax
as the platform `Probe`. It is evaluated once the platform `Probe` has passed,
and the record is published only while it passes, and withdrawn again when it
stops passing. A record without a `Probe` is published whenever the platform is.
Each record needs a distinct D-Bus object path. If two names resolve to the same
path after template expansion, no records of that platform are published. This
prevents withdrawing one record from removing another.

The `Probe` is not published on D-Bus, and template variables in it are not
replaced. Entity-manager logs when a record waits for its `Probe`, and when it
is later published or withdrawn.

This lets the platform `Probe` require only what identifies the platform, while
a board that is missing, or whose FRU cannot be read, costs only the records
that depend on it:

```json
{
  "Name": "GPU_SMA_0",
  "Type": "MCTPUSBDevice",
  "Board": "Nvidia RTX PRO 6000 Blackwell 0",
  "Probe": "FOUND('Nvidia RTX PRO 6000 Blackwell 0')"
}
```

## Describing the devices behind an MCTP bridge

An `MCTPUSBDevice` that acts as an MCTP bridge lists the devices reachable
through it in `BridgedEndpoints`. Each entry is a record in its own right and
may name a `Board` of its own, because a bridge and the devices behind it are
not necessarily on the same board; an entry that names none is on the bridge's.
The order matters: the Nth entry is assigned the Nth EID of the bridge's pool,
so entries must be listed in pool order.
