# Contributing to Entity Manager schemas

To remain consistent with the OpenBMC CPP source code file name guidelines,
entity manager configuration schema file names must be `lower_snake_case`.

## Adding new schemas

Schemas must explicitly enumerate all properties and use
`"additionalProperties": false` so mistakes can be found during validation.

New schemas should come with upstream configurations making use of them, either
in the same patch, within the relation chain, or gerrit topic.

A new schema should name the service which will consume it as part of the commit
message.

If `Type` can only have one value, the schema name should match it.

## Adding new hardware type entries

A patch adding configuration support for new hardware should provide a link to
documentation / datasheets about such hardware, if available. This can also
happen indirectly, through the link to another change or a corresponding kernel
commit.

## Adding new exposes property subschema

Add new `Exposes` subschemas to the schema directory, then reference them as
supported entry types. Use `exposes_record.json` for board entries and
`platform/platform_exposes_record.json` for platform entries.

Exposes element subschema must require a `Name` and `Type` property as these
properties are used for the object path and interface name.

## Adding new Dbus interfaces

To export new interfaces on the configuration parent object e.g.:
/xyz/openbmc_project/inventory/system/Board/RiserCard1 add additional subschema
to openbmc-dbus.json.

## x-dbus-type

All new schemas adding properties to be published on D-Bus should declare the
`x-dbus-type` annotation so that entity-manager knows which type to publish at
runtime.
