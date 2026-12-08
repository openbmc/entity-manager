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
for this to resolve, it is expected as a `FOUND(...)` precondition in the
platform `Probe`.

## Describing the devices behind an MCTP bridge

An `MCTPUSBDevice` that acts as an MCTP bridge lists the devices reachable
through it in `BridgedEndpoints`. Each entry is a record in its own right and
may name a `Board` of its own, because a bridge and the devices behind it are
not necessarily on the same board; an entry that names none is on the bridge's.
The order matters: the Nth entry is assigned the Nth EID of the bridge's pool,
so entries must be listed in pool order.

## Values the platform owns for records of other configurations

A configuration for a device that many platforms use, such as an add-in card or
a drive, cannot know the values each platform decides for it: the sensor names
that tell slots apart, the thresholds, or the power state the sensors depend on.
The `Overrides` array of a platform configuration states them, one record for
each record of another configuration. Entity-manager sets the `Properties` of an
override in that record before the record is published, so every consumer of the
record sees the platform's values; changing a value in one consumer instead
would leave the others with the original one. The overrides are not published
themselves, and only a platform configuration may have them.

```json
{
  "Name": "Example Platform",
  "Type": "Platform",
  "Probe": "xyz.openbmc_project.FruDevice({'PRODUCT_PRODUCT_NAME': 'Example'})",
  "Exposes": [],
  "Overrides": [
    {
      "Address": "0x1f",
      "Bus": 24,
      "Name": "NIC0",
      "Properties": {
        "Name": "NIC0_TEMP_C",
        "PowerState": "On"
      },
      "TargetType": "TMP421"
    }
  ]
}
```

The record to change is the one of type `TargetType` at the given `Bus` and
`Address`, whichever device is installed there, so the selection does not depend
on the name a vendor gave the record. Which properties may be set depends on
`TargetType` and is listed in the schema. A platform configuration with nothing
else to expose has an empty `Exposes` array. The values are not
template-expanded, so none of them may contain `$`.

Several overrides may select one record as long as they set different
properties. A property that more than one of them sets has no right value, so
none of them is applied to it and an error is logged. An override that selects
more than one record is not applied either, and neither are the overrides of a
platform configuration that was found more than once, since a platform
configuration describes one system. State the value in one platform
configuration, or make the Probes of the platform configurations exclusive, for
example with `NOT`.

Unlike the `Bind` and `DisableNode` keys, which only reach records already found
when the configuration naming them is scanned, the values are set once the scan
is complete, so the order in which the two configurations are found does not
matter. The record keeps the value it had before an override set it. When no
override states the property any more, for example because the platform
configuration was not found again, the property goes back to that value, or is
removed if the override had added it. A platform configuration that was found
before a restart still counts until entity-manager reports it removed, so a scan
that has not found it yet takes nothing back.

A value stays as it is until the platform's value changes: one changed at
runtime and persisted, such as a threshold, is kept across restarts, and it is
replaced, with a log message, when the platform configuration states another
value. When the record was published before the values were set, it is published
again with them.

A `Thresholds` value replaces the whole array of the record, so every entry
names the sensor it is for with `Index`: 1 is the sensor named by `Name`, and
`k` is the one named by `Name{k-1}`, except that 2 and 3 may also be
`NamePressure` and `NameHumidity`. Thresholds with an `Index` that the record
has no sensor for, or for a channel that the record's `Labels` leaves out, are
not applied and an error is logged, since they would replace the working ones.

Entity-manager does not rewrite what refers to a sensor by name, because it
cannot see all the names a daemon publishes from a record, such as those that
`Labels` filters out. A new `Name` is therefore not applied, and an error is
logged, when a `Pid`, `Stepwise` or virtual sensor record of the same
configuration refers to the old name, when another record already has the new
name, or when a reference written as a regular expression would match only the
new name. A reference to the old name in another configuration is logged and the
name still changes, so the platform states the new name in the records of its
own that refer to the sensor.
