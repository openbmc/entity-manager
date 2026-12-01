# Entity Manager DBus API

The Entity Manager is in charge of inventory management by scanning JSON files
and representing the data on DBus in a meaningful way. For more information on
the internal structure of the Entity Manager, please refer to the README of the
Entity Manager. This file documents a consumers usage of the entity manager, and
is not a description of the internal workings.

## DBus Object

### Object Paths

#### Entities: `/xyz/openbmc_project/Inventory/Item/{Entity Type}/{Entity Name}`

Entities are top level json objects that describe a piece of hardware. They are
groups of configurations with few properties of their own, they are a container
type for most practical purposes.

#### Devices: `/xyz/openbmc_project/Inventory/Item/{Entity Type}/{Entity Name}/{Configuration}`

Configurations are components that are exposed when an entity is added to the
"global" system configuration. An example would be a TMP75 sensor that is
exposed when the front panel is detected.

**Example**:

```text
/xyz/openbmc_project/Inventory/Item/Board/Intel_Front_Panel/Front_Panel_Temp
```

### Interfaces

#### `xyz.openbmc_project.{InventoryType}`

See
[upstream types](https://github.com/openbmc/phosphor-dbus-interfaces/tree/master/yaml/xyz/openbmc_project/Inventory/Item)

- BMC
- Board
- Chassis
- CPU
- ...

These types closely align with Redfish types.

Entity objects describe pieces of physical hardware.

##### Properties

`unsigned int num_children`: Number of configurations under this entity.

The interface says what the object is, not how entity-manager came to create it,
so the configuration's own `Name`, `Type` and `Probe` are not on it. They are on
`xyz.openbmc_project.Configuration.Probe` instead.

#### `xyz.openbmc_project.Configuration.Probe`

How entity-manager matched the configuration that created this object. The
object of a platform configuration's record carries it too, with the record's
own `Name`, `Type` and `Probe`.

##### Properties

`std::string Name`: the configuration's name, with any template substitution
already applied. The object path is this name with the characters a path segment
cannot hold replaced.

`std::string Type`: the configuration's type, for example `Board`, or the
record's, for example `MCTPUSBDevice`.

`array[string] Probe`: the probe statements the configuration was matched with.

**Example**:

```text
path: /xyz/openbmc_project/inventory/system/board/Intel_Front_Panel
Interface: xyz.openbmc_project.Configuration.Probe
    string Name = "Intel Front Panel"
    string Type = "Board"
    array[string] Probe = ["xyz.openbmc_project.FruDevice({'BOARD_PRODUCT_NAME': 'Front Panel'})"]
```

#### `xyz.openbmc_project.Configuration`

Configuration objects describe components owned by the Entity.

##### Properties

Properties will contain all non-objects (simple types) exposed by the JSON.

**Example**:

```text
path: /xyz/openbmc_project/Inventory/Item/Board/Intel_Front_Panel/Front_Panel_Temp
Interface: xyz.openbmc_project.Configuration
    string name = "front panel temp"
    string address = "0x4D"
    string "bus" = "1"
```

#### `xyz.openbmc_project.Configuration.Object`

Exported alongside the type-specific interface on every object created from an
entry in a configuration's `Exposes` array, so that services can associate with
these objects whatever the entry's type. Entries in one `Exposes` array that
share a `Name` are published on one object, which then carries the type-specific
interface of each entry and this interface once. Entries added with `AddObject`
get it as well, and it is removed when the last entry on the object is deleted.

The interface has no properties. The entry's name and type remain on the
type-specific interface.

**Example**:

```text
path: /xyz/openbmc_project/inventory/system/board/Intel_Front_Panel/Front_Panel_Temp
Interface: xyz.openbmc_project.Configuration.Object
Interface: xyz.openbmc_project.Configuration.TMP75
    string Name = "front panel temp"
    string Type = "TMP75"
```

#### `xyz.openbmc_project.Device.{Object}.{index}`

{Object}s are members of the parent device that were originally described as
dictionaries. This allows for creating more complex types, while still being
able to get a picture of the entire system when doing a get managed objects
method call. Array objects will be indexed zero based.

##### Properties

All members of the dictionary.

**Example**:

```text
path: /xyz/openbmc_project/Inventory/Item/Board/Intel_Front_Panel/Front_Panel_Temp
Interface: xyz.openbmc_project.Device.threshold.0
    string direction = "greater than"
    int value = 55
```

## JSON Requirements

### JSON syntax requirements

Based on the above DBus object, there is an implicit requirement that device
objects may not have more than one level deep of dictionary or list of
dictionary. It is possible to extend in the future to allow nearly infinite
levels deep of dictionary with extending the
**xyz.openbmc_project.Device.{Object}** to allow
**xyz.openbmc_project.Device.{Object}.{SubObject}.{SubObject}** but that
complexity will be avoided until proven needed.

**Example**:

Legal:

```text
exposes :
[
    {
        "name" : "front panel temp",
        "property": {"key": "value"}
    }
]
```

Not Legal:

```text
exposes :
[
    {
        "name" : "front panel temp",
        "property": {
            "key": {
                "key2": "value"
            }
        }
    }
]
```
