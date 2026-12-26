[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$BuildDir,
    [Parameter(Mandatory = $true)][string]$QtBin,
    [Parameter(Mandatory = $true)][string]$OutDir,
    [string]$VCRedistDir = $env:VCToolsRedistDir,
    [string]$QtNoticesDir
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$build = (Resolve-Path -LiteralPath $BuildDir).ProviderPath
$qt = (Resolve-Path -LiteralPath $QtBin).ProviderPath
$output = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutDir)
$output = $output.TrimEnd([char]'\', [char]'/')
$outputName = Split-Path -Leaf $output
$outputParent = Split-Path -Parent $output
if (-not $outputName -or -not $outputParent) { throw 'OutDir must name a new package directory.' }
$zip = "$output.zip"
$digest = "$zip.sha256"
foreach ($path in @($output, $zip, $digest)) {
    if (Test-Path -LiteralPath $path) { throw "Output already exists: $path" }
}

$cache = Get-Content -LiteralPath (Join-Path $build 'CMakeCache.txt')
if ($cache -notcontains 'CMAKE_BUILD_TYPE:STRING=Release' -and
    -not ($cache -match '^CMAKE_CONFIGURATION_TYPES:[^=]+=(.*;)?Release(;.*)?$')) {
    throw 'BuildDir must be a CMake Release build.'
}
$qtRoot = Split-Path -Parent $qt
$expectedQt = (Resolve-Path -LiteralPath (Join-Path $qtRoot 'lib\cmake\Qt6')).ProviderPath
$qtEntry = $cache | Where-Object { $_ -match '^Qt6_DIR:[^=]+=' }
if (-not $qtEntry -or [IO.Path]::GetFullPath(($qtEntry -split '=', 2)[1]) -ne $expectedQt) {
    throw 'QtBin must belong to the Qt installation used to configure BuildDir.'
}
if (-not $VCRedistDir) { throw 'Run in an x64 MSVC developer shell or specify -VCRedistDir.' }
$crt = @(Get-ChildItem -Path (Join-Path $VCRedistDir 'x64\Microsoft.VC*.CRT\*.dll') -File)
foreach ($name in @('msvcp140.dll', 'vcruntime140.dll', 'vcruntime140_1.dll')) {
    if (-not ($crt | Where-Object Name -EQ $name)) { throw "Missing x64 MSVC redistributable DLL: $name" }
}

function Invoke-PackageCheck {
    param([string]$Program, [string[]]$Arguments, [string]$Label)

    $stdout = Join-Path $stage "$Label.stdout"
    $stderr = Join-Path $stage "$Label.stderr"
    $process = Start-Process -FilePath (Join-Path $package $Program) -ArgumentList $Arguments `
        -WorkingDirectory $package -WindowStyle Hidden -PassThru -RedirectStandardOutput $stdout -RedirectStandardError $stderr
    try {
        if (-not $process.WaitForExit(30000)) {
            $process.Kill()
            $process.WaitForExit()
            throw "$Label timed out."
        }
        $log = Get-Content -LiteralPath $stdout -Raw
        if ($process.ExitCode -ne 0) {
            $details = Get-Content -LiteralPath $stderr -Raw
            throw "$Label failed with exit code $($process.ExitCode).`n$log`n$details"
        }
        return $log
    } finally {
        $process.Dispose()
    }
}

New-Item -ItemType Directory -Path $outputParent -Force | Out-Null
$stage = Join-Path $outputParent ('.package-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $stage | Out-Null
$package = Join-Path $stage $outputName
$originalPath = $env:PATH
$qtEnvironment = @(Get-ChildItem Env: | Where-Object Name -Match '^(QT_|QML)')
try {
    New-Item -ItemType Directory -Path $package | Out-Null
    foreach ($name in @('monitor', 'simulator', 'bench', 'queue_latency', 'chunk_check')) {
        $folder = if ($name -in @('monitor', 'simulator')) { $name } else { 'bench' }
        $app = Join-Path $build "apps\$folder"
        if ($cache -match '^CMAKE_CONFIGURATION_TYPES:') { $app = Join-Path $app 'Release' }
        Copy-Item -LiteralPath (Join-Path $app "$name.exe") -Destination $package
    }
    Copy-Item -LiteralPath (Join-Path $repo 'configs') -Destination $package -Recurse
    Copy-Item -LiteralPath (Join-Path $repo 'LICENSE'), (Join-Path $repo 'docs\windows_release.md') -Destination $package
    $sbom = Join-Path $qtRoot 'sbom'
    if (Test-Path -LiteralPath $sbom) {
        Copy-Item -LiteralPath $sbom -Destination (Join-Path $package 'qt-sbom') -Recurse
    }
    if ($QtNoticesDir) {
        Copy-Item -LiteralPath (Resolve-Path -LiteralPath $QtNoticesDir).ProviderPath `
            -Destination (Join-Path $package 'qt-notices') -Recurse
    }
    $env:PATH = "$qt;$originalPath"
    $deploy = Join-Path $qt 'windeployqt.exe'
    & $deploy --release --qtpaths (Join-Path $qt 'qtpaths.exe') --dir $package `
        --no-compiler-runtime --include-plugins qwindows,qsqlite `
        (Join-Path $package 'monitor.exe') (Join-Path $package 'simulator.exe') (Join-Path $package 'bench.exe')
    if ($LASTEXITCODE -ne 0) { throw "windeployqt failed with exit code $LASTEXITCODE." }
    foreach ($dll in $crt) { Copy-Item -LiteralPath $dll.FullName -Destination $package }
    foreach ($file in @('platforms\qwindows.dll', 'sqldrivers\qsqlite.dll')) {
        if (-not (Test-Path -LiteralPath (Join-Path $package $file) -PathType Leaf)) {
            throw "Missing required Qt plugin: $file"
        }
    }
    Set-Content -LiteralPath (Join-Path $package 'qt.conf') -Encoding Ascii -Value '[Paths]', 'Prefix=.', 'Plugins=.'

    $env:PATH = "$env:SystemRoot\System32;$env:SystemRoot"
    foreach ($item in $qtEnvironment) { Remove-Item -LiteralPath ("Env:" + $item.Name) }
    Invoke-PackageCheck 'simulator.exe' @('--help') 'simulator' | Out-Null
    Invoke-PackageCheck 'bench.exe' @('--help') 'bench' | Out-Null
    Invoke-PackageCheck 'queue_latency.exe' @('--help') 'queue-latency' | Out-Null
    Invoke-PackageCheck 'chunk_check.exe' @('--samples', '2049', '--block', '256') 'chunk-check' | Out-Null
    foreach ($backend in @('sqlite', 'chunk')) {
        $db = Join-Path $stage "smoke-$backend.db"
        $log = Invoke-PackageCheck 'monitor.exe' @(
            '--config', 'configs/demo_single_motor.json', '--source', 'mock', '--storage', $backend,
            '--db', ('"{0}"' -f $db), '--auto-quit-ms', '4000', '--log-stdout'
        ) "monitor-$backend"
        $data = $db
        if ($backend -eq 'chunk') { $data += '.imc' }
        if ($log -notmatch 'Storage committed=[1-9]\d* duplicates=\d+ pending=0 rejected=0 failed=0' -or
            -not (Test-Path -LiteralPath $data -PathType Leaf) -or (Get-Item -LiteralPath $data).Length -eq 0) {
            throw "Storage smoke test failed for ${backend}.`n$log"
        }
        Write-Host "$backend smoke test passed."
    }

    $stageZip = Join-Path $stage "$outputName.zip"
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    [IO.Compression.ZipFile]::CreateFromDirectory(
        $package, $stageZip, [IO.Compression.CompressionLevel]::Optimal, $true)
    $hash = (Get-FileHash -LiteralPath $stageZip -Algorithm SHA256).Hash.ToLowerInvariant()
    $stageDigest = Join-Path $stage "$outputName.zip.sha256"
    [IO.File]::WriteAllText($stageDigest, "$hash  $outputName.zip`n")
    [IO.Directory]::Move($package, $output)
    [IO.File]::Move($stageZip, $zip)
    [IO.File]::Move($stageDigest, $digest)
    Write-Host "Package: $output`nArchive: $zip`nSHA-256: $digest"
} catch {
    Write-Warning "Packaging stopped. Work files and available smoke logs: $stage"
    throw
} finally {
    $env:PATH = $originalPath
    foreach ($item in $qtEnvironment) { Set-Item -LiteralPath ("Env:" + $item.Name) -Value $item.Value }
}

$resolvedStage = (Resolve-Path -LiteralPath $stage).ProviderPath
$resolvedParent = (Resolve-Path -LiteralPath $outputParent).ProviderPath
if ((Split-Path -Parent $resolvedStage) -eq $resolvedParent -and
    (Split-Path -Leaf $resolvedStage) -match '^\.package-[0-9a-f]{32}$') {
    Remove-Item -LiteralPath $resolvedStage -Recurse -Force
}
