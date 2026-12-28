# DEV-39 — The development broker lets `admin` use any topic, so no panel there needs an operator step to answer under its own id

## need

Panels that connect as `admin` stayed on disp/admin/ until an operator bound each ident. On the development broker the `admin` account may read and write every topic, so its panels use their own disp/<ident>/ at once (DEV-40 makes that the only namespace). The production broker keeps per-account namespaces (SEC-10, DEV-35): this rule is not applied there.

## accepts

- the development broker's ACL gives `admin` read and write on every topic, disp/# included, and `labctl ident bind` still grants other accounts exactly one ident each (`labctl_ident_test.sh`)
- the broker configuration marks the `admin` rule as development-only

## note

Decided 2026-10-17: the development broker trusts `admin` with every topic; any holder of that password can write any panel's topics there. Home Assistant keys a device on the announce `id`.
