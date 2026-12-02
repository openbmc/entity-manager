# Contributing to Entity Manager configurations

## Filename

To remain consistent with the OpenBMC CPP source code file name guidelines,
entity manager configuration file names must be `lower_snake_case`.

## Probe statement

A configurations `Probe` statement should have a match on a manufacturer
field when probing on IPMI FRU data. Such as:

- `BOARD_MANUFACTURER`
- `PRODUCT_MANUFACTURER`

This helps to avoid collisions between configurations for similarly named
hardware from different vendors and ensures the configuration was placed
in the appropriate vendor specific folder.

## Structure

Prefer to have one EM config per file. The schema allows multiple,
but it increases indentation, making configs less readable.
