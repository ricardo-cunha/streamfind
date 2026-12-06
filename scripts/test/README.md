# Packaged asset checks

Checks in this folder validate built, staged, or extracted streamfind assets.
Release builders invoke these checks after packaging; they are not development
scripts and are not listed by `sfdev script list`.

- `packaged/validate_native_dependencies.py` checks the native dependency
  closure for a staged package.
- `packaged/test-packaged-mcp.ps1` and
  `packaged/test-packaged-mcp-linux.py` smoke-test the packaged MCP runtime.
- `packaged/test-packaged-extension-layout.ps1` checks required extension
  directories in a package.
- `packaged/test-packaged-generated-plugin.ps1` and
  `packaged/test-packaged-generated-plugin-linux.sh` exercise a generated
  plugin against a packaged runtime.

Use the corresponding `sfdev package`, `sfdev release prepare`, or
`sfdev release verify` command so the package paths, repository `.venv`, and
platform environment are resolved consistently.
