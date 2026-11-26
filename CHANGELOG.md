# Changelog

## 1.1.1

- Check the size of the opened source before creating a plugin-initiated preview. Native opening in Notepad++ still begins with a host read.
- Keep read-only state tied to the preview document across tab switches, clones and reloads.
- Index content-type declarations once and charge their processing against the document work budget.
- Create exports with delete-on-close protection until the new file is committed. Existing destinations remain protected.
- Enable Control Flow Guard on the x64 release build and verify its PE metadata during packaging.

The x64 DLL reports file and product version `1.1.1.0`.
