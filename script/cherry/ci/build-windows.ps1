# Windows guest: incrementally build win32 dist zips in E:\win.
# Invoked by build-windows.sh through `prlctl exec` (as \\Mac\win-scripts\cherry-ci-build.ps1).
param(
  [Parameter(Mandatory = $true)][string]$Ref,
  [Parameter(Mandatory = $true)][string]$Version,
  [string]$Archs = "x64,arm64",
  [Parameter(Mandatory = $true)][string]$OutSub,
  [string]$Proxy = "none",
  [int]$Jobs = 14
)
# Native tools write to stderr; rely on explicit exit code checks instead.
$ErrorActionPreference = "Continue"

$env:PATH = "E:\bin;E:\depot_tools;C:\Program Files\Git\cmd;C:\Program Files\nodejs;" + $env:PATH
$env:DEPOT_TOOLS_WIN_TOOLCHAIN = "0"
$env:vs2026_install = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools"
$env:WINDOWSSDKDIR = "C:\Program Files (x86)\Windows Kits\10"
$env:GIT_CACHE_PATH = "E:\git-cache"
$env:SCCACHE_DIR = "E:\sccache"
$env:SCCACHE_CACHE_SIZE = "150G"
if ($Proxy -and $Proxy -ne "none") {
  Write-Output "[cherry-ci] using proxy $Proxy"
  $env:HTTP_PROXY = $Proxy
  $env:HTTPS_PROXY = $Proxy
  $env:NO_PROXY = "localhost,127.0.0.1,10.211.55.0/24"
} else {
  Write-Output "[cherry-ci] no proxy, connecting directly"
  Remove-Item Env:HTTP_PROXY, Env:HTTPS_PROXY -ErrorAction SilentlyContinue
}
$env:SENTRYCLI_SKIP_DOWNLOAD = "1"
$env:NODE_USE_ENV_PROXY = "0"

$Root = "E:\win"
$Src = "E:\win\src"
$OutDir = "\\Mac\artifacts\$OutSub"

function Invoke-Step([string]$Command) {
  Write-Output ">> $Command"
  cmd /c "$Command < NUL 2>&1"
  if ($LASTEXITCODE -ne 0) { throw "FAILED ($LASTEXITCODE): $Command" }
}

Write-Output "::group::[cherry-ci] Checkout CherryHQ/electron $Ref"
# gclient points origin at E:\git-cache, so always fetch from GitHub.
Invoke-Step "git -C $Src\electron fetch --no-tags https://github.com/CherryHQ/electron.git $Ref"
Invoke-Step "git -C $Src\electron checkout -f --detach FETCH_HEAD"
Invoke-Step "git -C $Src\electron log -1 --oneline"
Write-Output "::endgroup::"

Write-Output "::group::[cherry-ci] gclient sync"
Set-Location $Root
cmd /c "gclient sync -f --with_branch_heads --with_tags < NUL 2>&1"
if ($LASTEXITCODE -ne 0) {
  # electron_npm_deps can fail on Windows ARM64 (native postinstall downloads);
  # finish the remaining hooks the same way the initial setup did.
  Write-Output "gclient sync exited $LASTEXITCODE, running fallback hooks"
  Set-Location "$Src\electron"
  Invoke-Step "node script\yarn.js install --immutable --mode=skip-build"
  Set-Location $Root
  Invoke-Step "node src\electron\script\gen-siso-revision.js"
  Invoke-Step "python3 src\electron\script\pgo\download-profiles.py --targets win-x64,win-arm64"
  Invoke-Step "python3 src\electron\script\pgo\download-profiles.py --targets v8-builtins"
  Invoke-Step "gclient runhooks --spec=`"solutions=[{'name':'src','url':None,'deps_file':'DEPS','managed':False}]`""
}
Write-Output "::endgroup::"

& "E:\bin\sccache.exe" --start-server 2>&1 | Out-Null
& "E:\bin\sccache.exe" --zero-stats 2>&1 | Out-Null
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

Set-Location $Src
foreach ($arch in $Archs.Split(",")) {
  $arch = $arch.Trim()
  $out = "out\Release-$arch"
  Write-Output "::group::[cherry-ci] gn gen $out"
  New-Item -ItemType Directory -Force -Path $out | Out-Null
  $args_gn = @(
    'import("//electron/build/args/cherry_release.gn")',
    "target_cpu = `"$arch`"",
    "override_electron_version = `"$Version`"",
    'cc_wrapper = "sccache"'
  ) -join "`r`n"
  $current = ""
  if (Test-Path "$out\args.gn") { $current = (Get-Content "$out\args.gn" -Raw).Trim() }
  # Only touch args.gn when it changes, so gn/ninja stay incremental.
  if ($current -ne $args_gn) { $args_gn | Out-File -FilePath "$out\args.gn" -Encoding ascii }
  Get-Content "$out\args.gn"
  Invoke-Step "gn gen $out"
  Write-Output "::endgroup::"

  Write-Output "::group::[cherry-ci] ninja $out"
  # Compilers occasionally crash inside the VM; ninja resumes where it stopped.
  for ($attempt = 1; $attempt -le 3; $attempt++) {
    Write-Output ">> ninja -C $out -j $Jobs electron:electron_dist_zip (attempt $attempt)"
    cmd /c "ninja -C $out -j $Jobs electron:electron_dist_zip < NUL 2>&1"
    if ($LASTEXITCODE -eq 0) { break }
    if ($attempt -eq 3) { throw "ninja $out failed 3 times" }
    Write-Output "::warning::ninja $out failed (attempt $attempt), retrying"
  }
  Write-Output "::endgroup::"

  Write-Output "::group::[cherry-ci] verify $out\dist.zip"
  Invoke-Step "python3 electron\script\zip_manifests\check-zip-manifest.py $out\dist.zip electron\script\zip_manifests\dist_zip.win.$arch.manifest"
  Copy-Item "$out\dist.zip" "$OutDir\electron-v$Version-win32-$arch.zip" -Force
  Write-Output "::endgroup::"
}

& "E:\bin\sccache.exe" --show-stats
Write-Output "CHERRY_BUILD_OK windows $Archs"
exit 0
