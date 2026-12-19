# Demo workflow commands

`sfdev workflows` creates editable demo projects under `tmp/projects/` through
the MCP interface. The streamfind service must already be running. These builder
commands validate and save the workflow without executing its operations.

```powershell
sfdev workflows nta [--project-name NAME] [--url ENDPOINT] [--force]
sfdev workflows impurities [--project-name NAME] [--url ENDPOINT] [--fixture-path PATH] [--force]
sfdev workflows quantification [--project-name NAME] [--url ENDPOINT] [--force]
sfdev workflows quantification --without-internal-standards [--project-name NAME] [--url ENDPOINT] [--force]
sfdev workflows opcua-ph [--project-name NAME] [--url ENDPOINT] [--force]
sfdev workflows generic-nodes [--project-name NAME] [--url ENDPOINT] [--force]
sfdev workflows vandeemter [--project-name NAME] [--url ENDPOINT] [--force]
```

NTA uses the bundled wastewater demo. Quantification uses the MRM calibration
demo with internal standards by default; `--without-internal-standards` selects
the direct-response variant. Both MRM workflows resolve `example-data:` assets
from the shared `streamfind.data` checkout and fail if a referenced file is
missing. Data defaults to `<user>/.streamfind/streamfind.data/data`; use
`STREAMFIND_EXAMPLE_DATA_ROOT` or `STREAMFIND_HOME` to select another location.
The default internal-standard workflow template is
`cpp/plugins/mass_spec/resources/workflows/mrm-calibration.json`; its method,
analysis assignments, peak-search settings, and canvas positions are kept in
sync with the multi-compound development project. `sfdev workflows
quantification` builds from this same template.
The OPC UA pH meter workflow uses `opc.tcp://localhost:4841`, reads pH
(`ns=7;i=6113`) and temperature (`ns=7;i=6118`), and captures a short time
series. Creating the project does not start the OPC UA server.

The Van Deemter example reads the shared `generic/vandeemter` data for seven
flow rates in µL/min. Its For each body aligns three samples and three blanks,
subtracts the mean blank and a robust baseline, and selects the highest positive
corrected peak. Provisional t₀ is the mean time at minimum raw sample intensity.
It calculates u = L/t₀, N = 5.54(tR / width)² and H = L/N, then fits
H = A + B/u + C·u by unconstrained least squares. The width is measured at half
prominence. Length and diameter are editable variables, initially 3 mm and
0.35 mm. The fit table contains flow, velocity, height, fitted height and residuals.
The diameter also gives superficial velocity Q/area in the loop. The minimum
intensity time is a provisional marker and needs experimental confirmation before
interpreting the fit physically. Negative fitted coefficients can occur.
The impurity template uses user-supplied `ACC1_27166_4` fixtures. The setup
command does not download these files. Set `STREAMFIND_IMPURITIES_FIXTURE_ROOT`
for the current PowerShell session to the directory containing the blank,
sample, targets CSV, and MOL files, or pass `--fixture-path PATH` to either
`sfdev workflows impurities` or `sfdev workflows run impurities`. The direct
PowerShell builder accepts `-FixtureRoot`. For example:

```powershell
$env:STREAMFIND_IMPURITIES_FIXTURE_ROOT = 'D:\path\to\ACC1_27166_4_fixtures'
sfdev env show
sfdev workflows impurities
```

The environment-variable assignment is session-scoped unless configured in
the user's environment settings. There is no drive-specific default;
`sfdev env show` displays the configured path and whether it exists. When a
run reuses an existing project, its saved input paths are retained;
`--fixture-path` is applied when creating a project or with `--force` when
replacing it.

Default project names are `dev-nta-wastewater`,
`dev-impurities-acc1-27166`, `dev-mrm-quantification-with-internal-standards`,
and `dev-mrm-quantification-without-internal-standards`. Choose another
`--project-name` if a target already exists, or pass `--force` to replace it.
Close an open project in the app before replacing it. Builder `--dry-run`
prints the helper invocation and does not contact MCP or create a project.

To create a demo project when needed and run it through the package service on
the selected endpoint:

```powershell
sfdev workflows run nta [--project-name NAME] [--force]
sfdev workflows run impurities [--project-name NAME] [--fixture-path PATH] [--force]
sfdev workflows run quantification [--without-internal-standards] [--project-name NAME] [--force]
sfdev workflows run opcua-ph [--project-name NAME] [--ph-server-path PATH] [--force]
sfdev workflows run generic-nodes [--project-name NAME] [--url ENDPOINT] [--force]
sfdev workflows run vandeemter [--project-name NAME] [--url ENDPOINT] [--force]
```

The run command uses `tmp/packaged_build/bin/streamfind(.exe)` and starts or
reuses its tray-managed service. The default port is 8787 for the main
checkout and 8890 for a worktree. Pass `--url` for another allocated port.
Existing projects are reused as-is; `--force` replaces the project from the
selected demo before running. The command waits for completion.

The generic-nodes demo uses bundled CSV fixtures and a typed table variable.
It initializes the variable, appends each file's rows in a For each body,
then reads the final table and conditionally writes it to CSV. The runner
checks the four exported rows.

For `opcua-ph`, the run command starts `npm run lads-ph-meter` from
`$HOME/Documents/GitHub/lads-server-collection` when no process is listening on
port 4841. It waits for the endpoint before submitting the workflow and leaves
the server running so later runs can reuse it. Pass `--ph-server-path` when the
collection is in another directory. The collection's npm dependencies must
already be installed. Server output is logged under `tmp/logs/`.
