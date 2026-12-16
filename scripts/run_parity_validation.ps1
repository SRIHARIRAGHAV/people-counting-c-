param(
    [string]$ConfigFile = "",
    [string]$Video = "",
    [string]$Weights = "",
    [string]$PythonConfig = "",
    [string]$CppConfig = "",
    [string]$PythonProject = "",
    [string]$Device = "",
    [string]$MaxFrames = "",
    [string]$FrameSampling = "",
    [string]$PythonExecutable = "",
    [string]$BuildDir = "",
    [string]$ReportsDir = "",
    [string]$RunId = ""
)

$ErrorActionPreference = "Stop"
$CppRoot = [System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot ".."))
$CallerDir = (Get-Location).Path
if ([string]::IsNullOrWhiteSpace($ConfigFile)) {
    $ConfigFile = Join-Path $CppRoot "configs/parity_config.yaml"
} elseif (-not [System.IO.Path]::IsPathRooted($ConfigFile)) {
    $ConfigFile = Join-Path $CppRoot $ConfigFile
}
$ConfigFile = [System.IO.Path]::GetFullPath($ConfigFile)
$ConfigLoader = Join-Path $CppRoot "tools/load_parity_config.py"

function Stop-WithError([string]$Message) {
    throw "ERROR: $Message"
}

function Resolve-PythonCommand([string]$Candidate) {
    if ([string]::IsNullOrWhiteSpace($Candidate)) {
        return $null
    }
    if ($Candidate.Contains([System.IO.Path]::DirectorySeparatorChar) -or
        $Candidate.Contains([System.IO.Path]::AltDirectorySeparatorChar)) {
        $resolved = [System.IO.Path]::GetFullPath($Candidate)
        if (Test-Path -LiteralPath $resolved -PathType Leaf) {
            return $resolved
        }
        return $null
    }
    $command = Get-Command $Candidate -ErrorAction SilentlyContinue
    if ($null -ne $command) {
        return $command.Source
    }
    return $null
}

function Test-PythonYaml([string]$Executable) {
    & $Executable -c "import yaml" *> $null
    return ($LASTEXITCODE -eq 0)
}

if (-not (Test-Path -LiteralPath $ConfigFile -PathType Leaf)) {
    Stop-WithError "Parity YAML config does not exist: $ConfigFile"
}
if (-not (Test-Path -LiteralPath $ConfigLoader -PathType Leaf)) {
    Stop-WithError "YAML config loader does not exist: $ConfigLoader"
}

$PythonCandidates = @()
if (-not [string]::IsNullOrWhiteSpace($PythonExecutable)) {
    $explicitPython = Resolve-PythonCommand $PythonExecutable
    if ($null -eq $explicitPython) {
        Stop-WithError "Python executable is unavailable: $PythonExecutable"
    }
    $PythonCandidates += $explicitPython
} else {
    $PythonCandidates += @(
        (Join-Path $CppRoot "venv/Scripts/python.exe"),
        (Join-Path $CppRoot "../people-counting/venv/Scripts/python.exe"),
        (Join-Path $CppRoot "../people-counting/.venv/Scripts/python.exe"),
        (Resolve-PythonCommand "python")
    )
}
$BootstrapPython = $null
foreach ($candidate in $PythonCandidates) {
    if ($null -ne $candidate -and
        (Test-Path -LiteralPath $candidate -PathType Leaf) -and
        (Test-PythonYaml $candidate)) {
        $BootstrapPython = $candidate
        break
    }
}
if ($null -eq $BootstrapPython) {
    Stop-WithError "PyYAML is required. Install it with 'python -m pip install PyYAML'."
}

function Add-ConfigOverride(
    [System.Collections.Generic.List[string]]$Arguments,
    [string]$Name,
    [string]$Value
) {
    if (-not [string]::IsNullOrWhiteSpace($Value)) {
        $Arguments.Add($Name)
        $Arguments.Add($Value)
    }
}

$LoaderArguments = [System.Collections.Generic.List[string]]::new()
$LoaderArguments.Add("--config")
$LoaderArguments.Add($ConfigFile)
$LoaderArguments.Add("--cpp-root")
$LoaderArguments.Add($CppRoot)
$LoaderArguments.Add("--caller-dir")
$LoaderArguments.Add($CallerDir)
Add-ConfigOverride $LoaderArguments "--video" $Video
Add-ConfigOverride $LoaderArguments "--weights" $Weights
Add-ConfigOverride $LoaderArguments "--python-config" $PythonConfig
Add-ConfigOverride $LoaderArguments "--cpp-config" $CppConfig
Add-ConfigOverride $LoaderArguments "--python-root" $PythonProject
Add-ConfigOverride $LoaderArguments "--device" $Device
Add-ConfigOverride $LoaderArguments "--max-frames" $MaxFrames
Add-ConfigOverride $LoaderArguments "--frame-sampling" $FrameSampling
Add-ConfigOverride $LoaderArguments "--reports-directory" $ReportsDir
$LoaderArgumentArray = $LoaderArguments.ToArray()
$ConfigOutput = & $BootstrapPython $ConfigLoader @LoaderArgumentArray
if ($LASTEXITCODE -ne 0) {
    Stop-WithError "Could not load and validate $ConfigFile"
}
try {
    $Config = ($ConfigOutput -join "`n") | ConvertFrom-Json
} catch {
    Stop-WithError "The YAML loader returned invalid JSON: $($_.Exception.Message)"
}

$PythonRoot = $Config.project.python_root
$VideoPaths = @()
if ($Config.input.video -is [string]) {
    $VideoPaths = @($Config.input.video)
} else {
    $VideoPaths = @($Config.input.video)
}
$Video = if ($VideoPaths.Count -eq 1) { $VideoPaths[0] } else { "" }
$Weights = $Config.input.weights
$PythonConfig = $Config.configuration.python_config
$CppConfig = $Config.configuration.cpp_config
$Device = $Config.execution.device
$MaxFrames = [int]$Config.execution.max_frames
$FrameSampling = [int]$Config.execution.frame_sampling
$ReportsDir = $Config.output.reports_directory
if ([string]::IsNullOrWhiteSpace($BuildDir)) {
    $BuildDir = Join-Path $CppRoot "build"
} elseif (-not [System.IO.Path]::IsPathRooted($BuildDir)) {
    $BuildDir = Join-Path $CppRoot $BuildDir
}
$BuildDir = [System.IO.Path]::GetFullPath($BuildDir)
if ([string]::IsNullOrWhiteSpace($RunId)) {
    $RunId = (Get-Date).ToUniversalTime().ToString("yyyyMMddTHHmmssZ") + "_$PID"
}
if ($RunId -eq "." -or $RunId -eq ".." -or $RunId.Contains("/") -or
    $RunId.Contains([char]92)) {
    Stop-WithError "RunId must be a non-empty path-free name."
}

$ReportRoot = [System.IO.Path]::GetFullPath((Join-Path $CppRoot "reports"))
$ReportsDir = [System.IO.Path]::GetFullPath($ReportsDir)
$ReportSeparators = [char[]]@(
    [System.IO.Path]::DirectorySeparatorChar,
    [System.IO.Path]::AltDirectorySeparatorChar
)
$ReportPrefix = $ReportRoot.TrimEnd($ReportSeparators) + [System.IO.Path]::DirectorySeparatorChar
if (-not $ReportsDir.Equals(
        $ReportRoot,
        [System.StringComparison]::OrdinalIgnoreCase
    ) -and -not $ReportsDir.StartsWith(
        $ReportPrefix,
        [System.StringComparison]::OrdinalIgnoreCase
    )) {
    Stop-WithError "Reports directory must remain inside $ReportRoot: $ReportsDir"
}

$RunDir = Join-Path $ReportsDir $RunId
if (Test-Path -LiteralPath $RunDir) {
    Stop-WithError "Run directory already exists: $RunDir"
}
New-Item -ItemType Directory -Path $RunDir -Force | Out-Null
$Log = Join-Path $RunDir "execution.log"
$OriginalPythonPath = $env:PYTHONPATH
$OriginalReference = $env:PEOPLE_COUNTING_REFERENCE
$OriginalReplay = $env:PEOPLE_COUNTING_REPLAY
$IsBatchChild = $env:PEOPLE_COUNTING_PARITY_BATCH_CHILD -eq "1"
if ($IsBatchChild) {
    [System.IO.File]::WriteAllText(
        $Log,
        "",
        [System.Text.UTF8Encoding]::new($false)
    )
} else {
    Start-Transcript -Path $Log | Out-Null
}

function Invoke-Checked([string]$Description, [scriptblock]$Command) {
    Write-Host "==> $Description"
    & $Command
    if ($LASTEXITCODE -ne 0) {
        Stop-WithError "$Description failed."
    }
}

function Invoke-VideoSummary(
    [string]$VideoPath,
    [string]$OutputDirectory,
    [string]$FailureReason = "",
    [int]$ChildExitCode = 0
) {
    $arguments = [System.Collections.Generic.List[string]]::new()
    $arguments.Add((Join-Path $CppRoot "tools/write_parity_run_summary.py"))
    $arguments.Add("video")
    $arguments.Add("--video")
    $arguments.Add($VideoPath)
    $arguments.Add("--output-directory")
    $arguments.Add($OutputDirectory)
    $arguments.Add("--child-exit-code")
    $arguments.Add([string]$ChildExitCode)
    if (-not [string]::IsNullOrWhiteSpace($FailureReason)) {
        $arguments.Add("--failure-reason")
        $arguments.Add($FailureReason)
    }
    $argumentArray = $arguments.ToArray()
    $output = & $BootstrapPython @argumentArray
    if ($LASTEXITCODE -ne 0) {
        Stop-WithError "Could not write video summary for $VideoPath"
    }
    return ($output -join "`n")
}

try {
    Write-Host "Loaded YAML configuration: $ConfigFile"
    $Config | ConvertTo-Json -Depth 10 | Write-Host
    Write-Host "Resolved run directory: $RunDir"
    Write-Host "==> Validating configured input paths"
    $configuredFiles = [ordered]@{
        "Model weights" = $Weights
        "Python config" = $PythonConfig
        "C++ config" = $CppConfig
    }
    foreach ($entry in $configuredFiles.GetEnumerator()) {
        if (-not (Test-Path -LiteralPath $entry.Value -PathType Leaf)) {
            Stop-WithError "$($entry.Key) does not exist: $($entry.Value)"
        }
    }
    if ($VideoPaths.Count -eq 1 -and
        -not (Test-Path -LiteralPath $Video -PathType Leaf)) {
        Stop-WithError "Video does not exist: $Video"
    }
    if (-not (Test-Path -LiteralPath $PythonRoot -PathType Container)) {
        Stop-WithError "Python project does not exist: $PythonRoot"
    }
    if ($null -eq (Get-Command cmake -ErrorAction SilentlyContinue)) {
        Stop-WithError "CMake is required but was not found."
    }
    foreach ($requiredPath in @(
        (Join-Path $PythonRoot "tools/export_tracking_fixture.py"),
        (Join-Path $PythonRoot "tools/replay_tracking_fixture.py"),
        (Join-Path $CppRoot "tools/compare_parity.py"),
        (Join-Path $CppRoot "tools/people_counting_replay.cpp"),
        (Join-Path $CppRoot "CMakeLists.txt")
    )) {
        if (-not (Test-Path -LiteralPath $requiredPath -PathType Leaf)) {
            Stop-WithError "Required pipeline file does not exist: $requiredPath"
        }
    }
    if (-not $Config.validation.compare_results -and
        -not (Test-Path -LiteralPath (Join-Path $CppRoot "tools/write_skipped_parity_report.py") -PathType Leaf)) {
        Stop-WithError "Skipped parity report writer is missing."
    }

    if (-not [string]::IsNullOrWhiteSpace($PythonExecutable)) {
        $RuntimePython = $BootstrapPython
    } else {
        $RuntimePython = $null
        foreach ($candidate in @(
            (Join-Path $PythonRoot "venv/Scripts/python.exe"),
            (Join-Path $PythonRoot ".venv/Scripts/python.exe"),
            (Join-Path $CppRoot "venv/Scripts/python.exe"),
            $BootstrapPython
        )) {
            if ((Test-Path -LiteralPath $candidate -PathType Leaf)) {
                & $candidate -c "import cv2, yaml, torch, ultralytics" *> $null
                if ($LASTEXITCODE -eq 0) {
                    $RuntimePython = $candidate
                    break
                }
            }
        }
    }
    if ([string]::IsNullOrWhiteSpace($RuntimePython)) {
        $RuntimePython = $BootstrapPython
    }
    & $RuntimePython -c "import cv2, yaml, torch, ultralytics"
    if ($LASTEXITCODE -ne 0) {
        Stop-WithError "Required Python packages are missing. Install the Python project's requirements.txt."
    }

    if ($VideoPaths.Count -gt 1) {
        Write-Host "==> Processing $($VideoPaths.Count) configured videos independently"
        $summaryRecords = [System.Collections.Generic.List[string]]::new()
        $videoValidity = [System.Collections.Generic.List[bool]]::new()
        foreach ($videoPath in $VideoPaths) {
            $videoExists = Test-Path -LiteralPath $videoPath -PathType Leaf
            $videoValidity.Add($videoExists)
            if (-not $videoExists) {
                Write-Host "ERROR: Video does not exist: $videoPath"
            }
        }
        $videoIndex = 0
        foreach ($videoPath in $VideoPaths) {
            $videoIndex++
            $videoStem = [System.IO.Path]::GetFileNameWithoutExtension($videoPath)
            $safeVideoStem = [regex]::Replace($videoStem, "[^A-Za-z0-9_-]", "_").Trim("_")
            if ([string]::IsNullOrWhiteSpace($safeVideoStem)) {
                $safeVideoStem = "video"
            }
            $childRunId = "video_{0:D3}_{1}" -f $videoIndex, $safeVideoStem
            $childRunDir = Join-Path $RunDir $childRunId
            if (-not $videoValidity[$videoIndex - 1]) {
                $failureReason = "Video does not exist: $videoPath"
                New-Item -ItemType Directory -Path $childRunDir -Force | Out-Null
                [System.IO.File]::WriteAllText(
                    (Join-Path $childRunDir "execution.log"),
                    "$failureReason`n",
                    [System.Text.UTF8Encoding]::new($false)
                )
                $summaryRecords.Add(
                    (Invoke-VideoSummary $videoPath $childRunDir $failureReason)
                )
                continue
            }

            $childArguments = @(
                "-ConfigFile", $ConfigFile,
                "-Video", $videoPath,
                "-Weights", $Weights,
                "-PythonConfig", $PythonConfig,
                "-CppConfig", $CppConfig,
                "-PythonProject", $PythonRoot,
                "-Device", $Device,
                "-MaxFrames", [string]$MaxFrames,
                "-FrameSampling", [string]$FrameSampling,
                "-PythonExecutable", $RuntimePython,
                "-BuildDir", $BuildDir,
                "-ReportsDir", $RunDir,
                "-RunId", $childRunId
            )
            $childExitCode = 0
            $originalBatchChild = $env:PEOPLE_COUNTING_PARITY_BATCH_CHILD
            try {
                $env:PEOPLE_COUNTING_PARITY_BATCH_CHILD = "1"
                $childOutput = & $PSCommandPath @childArguments *>&1
                $childSucceeded = $?
                $childOutputText = $childOutput | Out-String
                [System.IO.File]::WriteAllText(
                    (Join-Path $childRunDir "execution.log"),
                    $childOutputText,
                    [System.Text.UTF8Encoding]::new($false)
                )
                Write-Host $childOutputText
                if (-not $childSucceeded) {
                    $childExitCode = 1
                }
            } catch {
                $childExitCode = 1
                $childError = "ERROR: $($_.Exception.Message)"
                Add-Content -LiteralPath (Join-Path $childRunDir "execution.log") `
                    -Value $childError
                Write-Host $childError
            } finally {
                $env:PEOPLE_COUNTING_PARITY_BATCH_CHILD = $originalBatchChild
            }
            $childFailureReason = ""
            if ($childExitCode -ne 0) {
                $childLog = Join-Path $childRunDir "execution.log"
                if (Test-Path -LiteralPath $childLog -PathType Leaf) {
                    $errorLines = @(
                        Get-Content -LiteralPath $childLog |
                            Where-Object { $_ -match "ERROR:" }
                    )
                    if ($errorLines.Count -gt 0) {
                        $childFailureReason = (
                            $errorLines[-1] -replace "^.*ERROR:\s*", ""
                        )
                    }
                }
                if ([string]::IsNullOrWhiteSpace($childFailureReason)) {
                    $childFailureReason = "Launcher failed for this video."
                }
            }
            $summaryRecords.Add(
                (Invoke-VideoSummary $videoPath $childRunDir `
                    $childFailureReason $childExitCode)
            )
        }

        $batchArguments = [System.Collections.Generic.List[string]]::new()
        $batchArguments.Add((Join-Path $CppRoot "tools/write_parity_run_summary.py"))
        $batchArguments.Add("batch")
        $batchArguments.Add("--output-json")
        $batchArguments.Add((Join-Path $RunDir "summary.json"))
        $batchArguments.Add("--output-md")
        $batchArguments.Add((Join-Path $RunDir "summary.md"))
        foreach ($record in $summaryRecords) {
            $batchArguments.Add("--record-json")
            $batchArguments.Add($record)
        }
        $batchArgumentArray = $batchArguments.ToArray()
        & $BootstrapPython @batchArgumentArray
        $summaryExitCode = $LASTEXITCODE
        $summaryMarkdown = Join-Path $RunDir "summary.md"
        if (Test-Path -LiteralPath $summaryMarkdown -PathType Leaf) {
            Get-Content -LiteralPath $summaryMarkdown -Raw | Write-Host
        }
        if ($summaryExitCode -ne 0) {
            Stop-WithError "Batch parity validation finished with a non-PASS verdict."
        }
        Write-Host "Batch parity validation completed: $RunDir"
        return
    }

    $PythonTestStatus = "SKIPPED"
    $CppTestStatus = "SKIPPED"
    $SyntheticTestStatus = "SKIPPED"
    if ($Config.validation.run_python_tests) {
        Invoke-Checked "Running Python reference tests" {
            Push-Location $PythonRoot
            try {
                $env:PYTHONPATH = "."
                & $RuntimePython -m unittest discover -s tests -p "test_*.py"
            } finally {
                Pop-Location
            }
        }
        Invoke-Checked "Running parity config tests" {
            & $RuntimePython (Join-Path $CppRoot "tests/test_parity_config.py")
        }
        $PythonTestStatus = "PASS"
    } else {
        Write-Host "==> Skipping Python tests (validation.run_python_tests is false)"
    }

    $Fixture = Join-Path $RunDir "tracking_fixture.jsonl"
    $Manifest = Join-Path $RunDir "tracking_fixture.manifest.json"
    Invoke-Checked "Exporting Python tracking fixture" {
        & $RuntimePython (Join-Path $PythonRoot "tools/export_tracking_fixture.py") `
            --video $Video --weights $Weights --python-config $PythonConfig `
            --output $Fixture --device $Device --max-frames $MaxFrames `
            --frame-sampling $FrameSampling
    }
    if (-not (Test-Path -LiteralPath $Fixture -PathType Leaf)) {
        Stop-WithError "Tracking fixture was not created: $Fixture"
    }
    if (-not (Test-Path -LiteralPath $Manifest -PathType Leaf)) {
        Stop-WithError "Fixture manifest was not created: $Manifest"
    }

    $PythonResults = Join-Path $RunDir "python_results.json"
    Invoke-Checked "Replaying Python counting" {
        & $RuntimePython (Join-Path $PythonRoot "tools/replay_tracking_fixture.py") `
            --fixture $Fixture --manifest $Manifest --python-config $PythonConfig `
            --output $PythonResults
    }

    Invoke-Checked "Configuring CMake" {
        cmake -S $CppRoot -B $BuildDir `
            -DPEOPLE_COUNTING_BUILD_TESTS=ON `
            -DPEOPLE_COUNTING_WITH_SQLITE=ON `
            -DCMAKE_BUILD_TYPE=Release
    }
    if ($Config.validation.run_cpp_tests) {
        Invoke-Checked "Building C++ targets" {
            cmake --build $BuildDir --parallel 4
        }
        Invoke-Checked "Running C++ tests" {
            ctest --test-dir $BuildDir --output-on-failure
            if ($LASTEXITCODE -ne 0) { Stop-WithError "CTest failed." }
            & (Join-Path $BuildDir "people_counting_tests.exe")
        }
        $CppTestStatus = "PASS"
    } else {
        Invoke-Checked "Building C++ replay executable" {
            cmake --build $BuildDir --target people_counting_replay --parallel 4
        }
        Write-Host "==> Skipping C++ tests (validation.run_cpp_tests is false)"
    }

    if ($Config.validation.run_synthetic_parity_tests) {
        Invoke-Checked "Running existing Python/C++ parity fixture" {
            Push-Location $CppRoot
            try {
                $env:PEOPLE_COUNTING_REFERENCE = $PythonRoot
                & $RuntimePython tests/verify_parity.py
            } finally {
                Pop-Location
            }
        }
        Invoke-Checked "Running synthetic parity tests" {
            Push-Location $CppRoot
            try {
                $env:PEOPLE_COUNTING_REPLAY =
                    Join-Path $BuildDir "people_counting_replay.exe"
                & $RuntimePython tests/test_recorded_video_parity.py
            } finally {
                Pop-Location
            }
        }
        $SyntheticTestStatus = "PASS"
    } else {
        Write-Host "==> Skipping synthetic parity tests (validation.run_synthetic_parity_tests is false)"
    }

    $TestResults = Join-Path $RunDir "test_results.json"
    $ComparisonStatus = if ($Config.validation.compare_results) {
        "PENDING"
    } else {
        "SKIPPED"
    }
    $TestResultsObject = [ordered]@{
        python_tests = $PythonTestStatus
        cpp_tests = $CppTestStatus
        synthetic_tests = $SyntheticTestStatus
        comparison = $ComparisonStatus
    }
    [System.IO.File]::WriteAllText(
        $TestResults,
        (($TestResultsObject | ConvertTo-Json) + "`n"),
        [System.Text.UTF8Encoding]::new($false)
    )

    $CppResults = Join-Path $RunDir "cpp_results.json"
    Invoke-Checked "Replaying C++ counting" {
        & (Join-Path $BuildDir "people_counting_replay.exe") `
            --fixture $Fixture --manifest $Manifest --cpp-config $CppConfig `
            --output $CppResults
    }

    $CompilerVersion = "unknown"
    try {
        $CompilerVersion = (& c++ --version | Select-Object -First 1)
    } catch {
        $CompilerVersion = "unknown"
    }
    if ($Config.validation.compare_results) {
        Invoke-Checked "Comparing results" {
            & $RuntimePython (Join-Path $CppRoot "tools/compare_parity.py") `
                --python-results $PythonResults --cpp-results $CppResults `
                --manifest $Manifest `
                --report-json (Join-Path $RunDir "parity_report.json") `
                --report-md (Join-Path $RunDir "parity_report.md") `
                --cxx-version $CompilerVersion --build-config "Release" `
                --test-results $TestResults
        }
    } else {
        Invoke-Checked "Writing skipped comparison reports" {
            & $RuntimePython (Join-Path $CppRoot "tools/write_skipped_parity_report.py") `
                --manifest $Manifest --test-results $TestResults `
                --report-json (Join-Path $RunDir "parity_report.json") `
                --report-md (Join-Path $RunDir "parity_report.md") `
                --cxx-version $CompilerVersion --build-config "Release"
        }
    }
    Write-Host "Parity validation completed: $RunDir"
    $summaryRecord = Invoke-VideoSummary $Video $RunDir
    $batchArguments = @(
        (Join-Path $CppRoot "tools/write_parity_run_summary.py"),
        "batch",
        "--output-json",
        (Join-Path $RunDir "summary.json"),
        "--output-md",
        (Join-Path $RunDir "summary.md"),
        "--record-json",
        $summaryRecord
    )
    & $BootstrapPython @batchArguments
    if ($LASTEXITCODE -ne 0) {
        Stop-WithError "Parity summary has a non-PASS verdict."
    }
    Get-Content -LiteralPath (Join-Path $RunDir "summary.md") -Raw |
        Write-Host
} finally {
    $env:PYTHONPATH = $OriginalPythonPath
    $env:PEOPLE_COUNTING_REFERENCE = $OriginalReference
    $env:PEOPLE_COUNTING_REPLAY = $OriginalReplay
    if (-not $IsBatchChild) {
        Stop-Transcript | Out-Null
    }
}
