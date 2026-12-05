param(
    [switch]$SkipHeadlessD3D9
)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path "$PSScriptRoot\..").Path
$msbuild = $env:VS_MSBUILD
if (!$msbuild -or !(Test-Path $msbuild)) {
    $cand = 'F:\Tools\VS2022BT\MSBuild\Current\Bin\MSBuild.exe'
    if (Test-Path $cand) { $msbuild = $cand }
}
if (!$msbuild) {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    $vs = & $vswhere -latest -version '[16.0,18.0)' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if ($vs) { $msbuild = "$vs\MSBuild\Current\Bin\MSBuild.exe" }
}
if (!$msbuild -or !(Test-Path $msbuild)) { throw 'MSBuild with C++ v142 tools is required.' }

& $msbuild "$repo\tests\shadow_bones.vcxproj" /p:Configuration=Release /p:Platform=Win32 /nologo /v:minimal
if ($LASTEXITCODE -ne 0) { throw 'Test build failed.' }
& "$repo\build\tests\shadow_bones.exe"
if ($LASTEXITCODE -ne 0) { throw 'Shadow bone regression tests failed.' }

& $msbuild "$repo\tests\lut_identity.vcxproj" /p:Configuration=Release /p:Platform=Win32 /nologo /v:minimal
if ($LASTEXITCODE -ne 0) { throw 'LUT identity test build failed.' }
Push-Location $repo
try { & "$repo\build\lut-test\lut_identity.exe"; if ($LASTEXITCODE -ne 0) { throw 'LUT identity tests failed.' } } finally { Pop-Location }

& $msbuild "$repo\tests\interior_shadow_math.vcxproj" /p:Configuration=Release /p:Platform=Win32 /nologo /v:minimal
if ($LASTEXITCODE -ne 0) { throw 'Interior shadow math test build failed.' }
& "$repo\build\interior-test\interior_shadow_math.exe"
if ($LASTEXITCODE -ne 0) { throw 'Interior shadow math tests failed.' }

& $msbuild "$repo\tests\point_shadow_schedule.vcxproj" /p:Configuration=Release /p:Platform=Win32 /nologo /v:minimal
if ($LASTEXITCODE -ne 0) { throw 'Point shadow schedule test build failed.' }
& "$repo\build\schedule-test\point_shadow_schedule.exe"
if ($LASTEXITCODE -ne 0) { throw 'Point shadow schedule tests failed.' }

& $msbuild "$repo\tests\frame_stats.vcxproj" /p:Configuration=Release /p:Platform=Win32 /nologo /v:minimal
if ($LASTEXITCODE -ne 0) { throw 'Frame statistics test build failed.' }
& "$repo\build\frame-test\frame_stats.exe"
if ($LASTEXITCODE -ne 0) { throw 'Frame statistics tests failed.' }

& $msbuild "$repo\tests\log_files.vcxproj" /p:Configuration=Release /p:Platform=Win32 /nologo /v:minimal
if ($LASTEXITCODE -ne 0) { throw 'Log file test build failed.' }
& "$repo\build\log-test\log_files.exe"
if ($LASTEXITCODE -ne 0) { throw 'Log file tests failed.' }

& $msbuild "$repo\tests\log_scrub.vcxproj" /p:Configuration=Release /p:Platform=Win32 /nologo /v:minimal
if ($LASTEXITCODE -ne 0) { throw 'Log scrub test build failed.' }
& "$repo\build\scrub-test\log_scrub.exe"
if ($LASTEXITCODE -ne 0) { throw 'Log scrub tests failed.' }

& $msbuild "$repo\tests\effect_selftest.vcxproj" /p:Configuration=Release /p:Platform=Win32 /nologo /v:minimal
if ($LASTEXITCODE -ne 0) { throw 'Effect self-test check build failed.' }
$stOut = & "$repo\build\selftest-test\effect_selftest.exe" "$repo\build\selftest-test" 2>&1
$stRc = $LASTEXITCODE
$stOut | ForEach-Object { Write-Output $_ }
if ($stRc -ne 0) {
    if ($SkipHeadlessD3D9 -and (($stOut -join "`n") -match 'no D3D9 device')) {
        Write-Output 'SKIP: effect_selftest (no D3D9 device in headless session)'
    } else {
        throw 'Effect self-test checks failed.'
    }
}

& $msbuild "$repo\tests\material_rules.vcxproj" /p:Configuration=Release /p:Platform=Win32 /nologo /v:minimal
if ($LASTEXITCODE -ne 0) { throw 'Material rules test build failed.' }
& "$repo\build\material-test\material_rules.exe" "$repo\resource\VegasShaders.materials.txt"
if ($LASTEXITCODE -ne 0) { throw 'Material rules table checks failed.' }

& $msbuild "$repo\tests\flash_rule.vcxproj" /p:Configuration=Release /p:Platform=Win32 /nologo /v:minimal
if ($LASTEXITCODE -ne 0) { throw 'Flash rule test build failed.' }
& "$repo\build\flash-test\flash_rule.exe"
if ($LASTEXITCODE -ne 0) { throw 'Flash rule tests failed.' }

& $msbuild "$repo\tests\setting_changes.vcxproj" /p:Configuration=Release /p:Platform=Win32 /nologo /v:minimal
if ($LASTEXITCODE -ne 0) { throw 'Setting changes test build failed.' }
& "$repo\build\settings-test\setting_changes.exe"
if ($LASTEXITCODE -ne 0) { throw 'Setting changes (SETTING batch rule) tests failed.' }

& $msbuild "$repo\tests\unsaved_settings.vcxproj" /p:Configuration=Release /p:Platform=Win32 /nologo /v:minimal
if ($LASTEXITCODE -ne 0) { throw 'Unsaved settings test build failed.' }
& "$repo\build\unsaved-test\unsaved_settings.exe"
if ($LASTEXITCODE -ne 0) { throw 'Unsaved settings (menu marks) tests failed.' }
