# Availability and compatibility

streamfind is a native C++ analytical platform with a browser app, a shared
project service, an MCP server, and backend plugins. Native packages target
Windows x64 and Linux x86_64. The service coordinates app and MCP access;
workflow definitions, project configuration, and execution state are stored in
DuckDB, while published result payloads live in the project's `data/` directory
inside its `.sf` folder.

## Available interfaces

| Interface | Current availability | Recommended use |
| --- | --- | --- |
| C++ backend runtime | Version {{ streamfind_version }} packages for Windows x64 and Linux x86_64 | Project, workflow, and plugin processing |
| MCP server | Included in the C++ packages | Applications and AI agents using the shared operation catalogue |
| React web app | Browser interface using the C++ service | Interactive project and workflow work |
| C++ backend plugins | Built-in plugins and the SDK embedded in each runtime archive | Add native operations and plugin capabilities |
| Frontend plugins | TypeScript plugin contracts in the frontend workspace | Add UI capabilities, viewers, and editors |

See [Releases](releases.md) for package downloads and checksums.

## Native capabilities

The current native packages include:

- DuckDB-backed project creation, inspection, configuration, workflow, cache, and
  audit operations;
- catalogue-backed MCP Operations and operation-graph schemas;
- mass-spectrometry analysis management and metadata/query operations;
- raw and persisted spectrum and chromatogram access;
- native mzML and vendor-container reader implementations;
- feature-processing and non-target-analysis operations, subject to the
  selected file format and workflow parameters;
- Raman and infrared spectrum ingestion and processing for supported file
  formats;
- sensor-data operations for OPC UA, MQTT, and canonical sensor time-series
  processing; and
- calibration and sample quantification operations in the mass-spectrometry
  plugin.

Vendor-specific behavior depends on the file format and the available fixture
or data source. A package should not be interpreted as support for every vendor
format merely because a reader exists in the catalogue.

## MCP usage model

The native C++ server uses JSON-RPC over standard input/output.

- `initialize` provides usage instructions.
- `tools/list` exposes the stable API command set without requiring a connected
  project. Plugin operations are not advertised as individual tools.
- `get_operations` and `get_operation` discover operation IDs and expose their
  operation-specific schemas and typed ports.
- Execute plugin operations through the generic `run_operation` command. It
  requires `project_path`; operation-specific parameters go in `arguments`.
- `add_operation` persists operation nodes and their JSON parameters.
- `connect_operations` persists typed output-to-input connections.
- `validate_workflow` checks the complete graph before execution.
- `run_workflow` executes the graph and publishes immutable results.

The [C++ MCP quickstart](quickstart/cpp-mcp.md) provides the current request
flow.

## Compatibility scope

The native packages do not promise:

- a stable cross-version C++ ABI;
- identical support for every vendor format on every platform;
- automatic installation of Java, MetFrag, or other optional scientific tools;

Backend and frontend plugin contracts evolve with the streamfind runtime. Use a
matching runtime archive and embedded SDK version; cross-version C++ ABI stability is
not guaranteed. See [Plugin development](plugin-development.md) for the two
plugin surfaces. The separate legacy R package documents its own capabilities
and does not connect to the current native Result Runtime; see [R package
(legacy)](index.md#r-package-legacy).

## Vendor compatibility and trademarks

streamfind is an independent open-source project and is not affiliated
with, sponsored by, or endorsed by Agilent, SCIEX, Bruker, Shimadzu,
Waters, or any other vendor referenced in the compatibility documentation.

Vendor names, product names, trademarks, and file-format names identify
compatibility only. streamfind does not redistribute vendor software, vendor
SDKs, vendor DLLs, or vendor proprietary runtime components.

Compatibility is based on native file structures and datasets validated by the
project. Support for a vendor format, instrument family, acquisition mode, or
calibration variant is not implied merely because a reader exists.

SCIEX WIFF2 decryption is not implemented.

See the root [`NOTICE.md`](https://github.com/ricardo-cunha/streamfind/blob/main/NOTICE.md)
for the distribution notice and compatibility boundaries.

The browser application is backed by the C++ service.
Both native archives include the built static assets and launchers under `bin/`;
`streamfind-app` opens the app and `streamfind` manages the shared service.
The app uses the C++ backend's public service boundary and does not contain a
second persistence or plugin-processing implementation. See [Web app](web-app.md)
and [Plugin development](plugin-development.md) for package-based development
verification.
