param(
    [Parameter(Mandatory = $true)][string]$Video,
    [Parameter(Mandatory = $true)][string]$Weights,
    [Parameter(Mandatory = $true)][string]$PythonConfig,
    [Parameter(Mandatory = $true)][string]$CppConfig,
    [ValidateSet("cpu", "cuda")][string]$Device = "cpu",
    [int]$MaxFrames = 0,
    [int]$FrameSampling = 1,
    [string]$PythonProject = "",
    [string]$PythonExecutable = "",
    [string]$BuildDir = "",
    [string]$ReportsDir = "",
    [string]$RunId = ""
)

$ErrorActionPreference = "Stop"
$CppRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
if ([string]::IsNullOrWhiteSpace($PythonProject)) {
    $PythonProject = (Resolve-Path (Join-Path $CppRoot "../people-counting")).Path
} else {
    $PythonProject = (Resolve-Path $PythonProject).Path
}
if ([string]::IsNullOrWhiteSpace($BuildDir)) {
    $BuildDir = Join-Path $CppRoot "build"
}
if ([string]::IsNullOrWhiteSpace($ReportsDir)) {
    $ReportsDir = Join-Path $CppRoot "reports/parity_runs"
}
if ([string]::IsNullOrWhiteSpace($RunId)) {
    $RunId = (Get-Date).ToUniversalTime().ToString("yyyyMMddTHHmmssZ")
}

function Stop-WithError([string]$Message) {
    Write-Error "ERROR: $Message"
    exit 1
}

function Invoke-Checked([string]$Description, [scriptblock]$Command) {
    Write-Host "==> $Description"
    & $Command
    if ($LASTEXITCODE -ne 0) {
        Stop-WithError "$Description failed."
    }
}

foreach ($path in @($Video, $Weights, $PythonConfig, $CppConfig)) {
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) {
        Stop-WithError "Required file does not exist: $path"
    }
}

if ([string]::IsNullOrWhiteSpace($PythonExecutable)) {
    $candidate = Join-Path $CppRoot "venv/Scripts/python.exe"
    if (Test-Path -LiteralPath $candidate) {
        $PythonExecutable = $candidate
    } else {
        $candidate = Join-Path $PythonProject "venv/Scripts/python.exe"
        if (Test-Path -LiteralPath $candidate) {
            $PythonExecutable = $candidate
        } else {
            $PythonExecutable = "python"
        }
    }
}

New-Item -ItemType Directory -Path $ReportsDir -Force | Out-Null
$runDir = Join-Path $ReportsDir $RunId
if (Test-Path -LiteralPath $runDir) {
    Stop-WithError "Run directory already exists: $runDir"
}
New-Item -ItemType Directory -Path $runDir | Out-Null
$log = Join-Path $runDir "execution.log"
Start-Transcript -Path $log | Out-Null

try {
    & $PythonExecutable -c "import cv2, yaml, torch, ultralytics"
    if ($LASTEXITCODE -ne 0) {
        Stop-WithError "Python environment lacks cv2, yaml, torch, or ultralytics."
    }

    Invoke-Checked "Configuring and building C++" {
        cmake -S $CppRoot -B $BuildDir `
            -DPEOPLE_COUNTING_BUILD_TESTS=ON `
            -DPEOPLE_COUNTING_WITH_SQLITE=ON `
            -DCMAKE_BUILD_TYPE=Release
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
        cmake --build $BuildDir --parallel 4
    }

    Invoke-Checked "Running C++ tests" {
        ctest --test-dir $BuildDir --output-on-failure
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
        & (Join-Path $BuildDir "people_counting_tests.exe")
    }

    Invoke-Checked "Running Python tests" {
        Push-Location $PythonProject
        try {
            $env:PYTHONPATH = "."
            & $PythonExecutable -m unittest discover -s tests -p "test_*.py"
        } finally {
            Pop-Location
        }
    }

    Invoke-Checked "Running existing parity fixture" {
        Push-Location $CppRoot
        try {
            $env:PEOPLE_COUNTING_REFERENCE = $PythonProject
            & $PythonExecutable tests/verify_parity.py
        } finally {
            Pop-Location
        }
    }

    Invoke-Checked "Running synthetic parity tests" {
        Push-Location $CppRoot
        try {
            $env:PEOPLE_COUNTING_REPLAY = Join-Path $BuildDir "people_counting_replay.exe"
            & $PythonExecutable tests/test_recorded_video_parity.py
        } finally {
            Pop-Location
        }
    }

    $testResults = Join-Path $runDir "test_results.json"
    @{
        python_tests = "PASS"
        cpp_tests = "PASS"
        synthetic_tests = "PASS"
    } | ConvertTo-Json | Set-Content -LiteralPath $testResults -Encoding utf8

    $fixture = Join-Path $runDir "tracking_fixture.jsonl"
    $manifest = Join-Path $runDir "manifest.json"
    Invoke-Checked "Exporting Python tracking fixture" {
        & $PythonExecutable (Join-Path $PythonProject "tools/export_tracking_fixture.py") `
            --video $Video --weights $Weights --python-config $PythonConfig `
            --output $fixture --device $Device --max-frames $MaxFrames `
            --frame-sampling $FrameSampling
    }
    Copy-Item "$fixture.manifest.json" $manifest

    $pythonResults = Join-Path $runDir "python_results.json"
    Invoke-Checked "Replaying Python counting" {
        & $PythonExecutable (Join-Path $PythonProject "tools/replay_tracking_fixture.py") `
            --fixture $fixture --manifest $manifest --python-config $PythonConfig `
            --output $pythonResults
    }

    $cppResults = Join-Path $runDir "cpp_results.json"
    Invoke-Checked "Replaying C++ counting" {
        & (Join-Path $BuildDir "people_counting_replay.exe") `
            --fixture $fixture --manifest $manifest --cpp-config $CppConfig `
            --output $cppResults
    }

    $compiler = "unknown"
    try {
        $compiler = (& c++ --version | Select-Object -First 1)
    } catch {
        $compiler = "unknown"
    }
    Invoke-Checked "Comparing results" {
        & $PythonExecutable (Join-Path $CppRoot "tools/compare_parity.py") `
            --python-results $pythonResults --cpp-results $cppResults `
            --manifest $manifest --report-json (Join-Path $runDir "parity_report.json") `
            --report-md (Join-Path $runDir "parity_report.md") `
            --cxx-version $compiler --build-config "Release" `
            --test-results $testResults
    }
    Write-Host "Parity validation completed: $runDir"
} finally {
    Stop-Transcript | Out-Null
}
