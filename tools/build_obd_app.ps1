param(
    [ValidateSet('build', 'menuconfig', 'reconfigure', 'size')]
    [string]$Action = 'build',
    [string]$IdfPath = 'E:\esp\v6.0.2\esp-idf',
    [string]$Python = 'C:\Espressif\tools\python\v6.0.2\venv\Scripts\python.exe',
    [string]$ToolsPath = 'C:\Espressif\tools'
)
$ErrorActionPreference = 'Stop'
$obdRoot = Split-Path $PSScriptRoot -Parent
if (!(Test-Path -LiteralPath (Join-Path $IdfPath 'tools\idf.py'))) { throw 'ESP-IDF 6.0.2 is required.' }
if (!(Test-Path -LiteralPath $Python)) { throw 'Select the installed ESP-IDF Python toolchain.' }
$env:IDF_PATH = $IdfPath
$env:ESP_IDF_VERSION = '6.0'
$env:IDF_VERSION = 'v6.0.2'
$env:IDF_TOOLS_PATH = $ToolsPath
$env:IDF_PYTHON_ENV_PATH = Split-Path (Split-Path $Python -Parent) -Parent
$env:IDF_COMPONENT_CACHE_PATH = Join-Path $obdRoot 'tools\obd-runtime\component-cache'
$env:CCACHE_DIR = Join-Path $obdRoot 'tools\obd-runtime\ccache'
$env:IDF_CCACHE_ENABLE = '0'
# EIM stores tools at <root>/<name>/<version>, while idf_tools installs them at
# <root>/tools/<name>/<version>. Resolve both layouts using this IDF's exact
# recommended versions; do not change the shared installation or skip checks.
$obdSpecs = Get-Content -LiteralPath (Join-Path $IdfPath 'tools\tools.json') -Raw | ConvertFrom-Json
$obdPaths = @((Split-Path $Python -Parent))
foreach ($obdName in @('xtensa-esp-elf', 'esp32ulp-elf', 'cmake', 'ninja', 'esp-rom-elfs')) {
    $obdSpec = $obdSpecs.tools | Where-Object { $_.name -eq $obdName }
    $obdVersion = ($obdSpec.versions | Where-Object { $_.status -eq 'recommended' }).name
    $obdInstalled = $null
    foreach ($obdLayout in @('tools', '')) {
        $obdCandidate = Join-Path (Join-Path (Join-Path $ToolsPath $obdLayout) $obdName) $obdVersion
        if (Test-Path -LiteralPath $obdCandidate) { $obdInstalled = $obdCandidate; break }
    }
    if (!$obdInstalled) { throw "Required installed tool missing: $obdName $obdVersion" }
    foreach ($obdParts in $obdSpec.export_paths) {
        $obdBin = $obdInstalled
        foreach ($obdPart in $obdParts) { $obdBin = Join-Path $obdBin $obdPart }
        $obdPaths += $obdBin
    }
    foreach ($obdVariable in $obdSpec.export_vars.PSObject.Properties) {
        $obdValue = $obdVariable.Value.Replace('${TOOL_PATH}', $obdInstalled)
        [Environment]::SetEnvironmentVariable($obdVariable.Name, $obdValue, 'Process')
    }
}
$env:PATH = ($obdPaths -join ';') + ';' + $env:PATH
$obdProject = Join-Path $obdRoot 'firmware\obd-1.75b'
$obdBuild = Join-Path $obdRoot 'build-obd'
& $Python (Join-Path $IdfPath 'tools\idf.py') -C $obdProject -B $obdBuild `
    '-D' "SDKCONFIG=$obdBuild\sdkconfig" $Action
exit $LASTEXITCODE
