param(
    [Parameter(Mandatory)][string]$Tag,
    [Parameter(Mandatory)][ValidatePattern('\A[0-9a-f]{40}\z')][string]$Commit,
    [Parameter(Mandatory)][string]$Directory
)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
if ($Tag -cnotmatch '\Av([0-9]+\.[0-9]+\.[0-9]+)\z') {
    throw "Invalid release tag '$Tag'. Expected vX.Y.Z."
}
$version = $Matches[1]
$packageName = "acemd-$version-windows-x64"
$zipName = "$packageName.zip"

$runs = @(gh api --method GET --paginate "repos/$env:GH_REPO/actions/workflows/windows.yml/runs" `
    -f event=push -f status=success -f "head_sha=$Commit" -f per_page=100 --jq '.workflow_runs[].id')
if ($LASTEXITCODE -ne 0) {
    throw "Could not query Windows CI for commit $Commit."
}
if (!$runs.Count) {
    throw "No successful Windows x64 branch build for commit $Commit. Wait for branch CI before rerunning the release."
}

$package = $null
foreach ($run in $runs) {
    $candidate = Join-Path $Directory $run
    gh run download $run --name acemd-windows-x64 --dir $candidate
    if ($LASTEXITCODE -eq 0 -and (Test-Path -LiteralPath (Join-Path $candidate $zipName) -PathType Leaf) -and
        (Test-Path -LiteralPath (Join-Path $candidate "$zipName.sha256") -PathType Leaf)) {
        $package = $candidate
        Write-Host "Using Windows x64 CI run $run for commit $Commit."
        break
    }
}
if (!$package) {
    throw "No available Windows x64 branch artifact for commit $Commit contains $zipName and its checksum."
}

$zip = Join-Path $package $zipName
$checksum = "$zip.sha256"

$checksumLine = Get-Content -LiteralPath $checksum -Raw
if ($checksumLine -cnotmatch "\A([0-9a-fA-F]{64})  $([regex]::Escape($zipName))(?:\r?\n)?\z" -or
    (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash -ne $Matches[1]) {
    throw "The SHA-256 file does not match $zipName."
}

$archive = [IO.Compression.ZipFile]::OpenRead((Resolve-Path -LiteralPath $zip).Path)
try {
    $entry = $archive.GetEntry("$packageName/acemd.exe")
    if (!$entry) {
        throw "Missing acemd.exe in $zipName."
    }
    $exe = Join-Path (Resolve-Path -LiteralPath $package).Path 'acemd.exe'
    [IO.Compression.ZipFileExtensions]::ExtractToFile($entry, $exe, $true)
} finally {
    $archive.Dispose()
}
$productVersion = (Get-Item -LiteralPath $exe).VersionInfo.ProductVersion
if ($productVersion -cne "$version.0") {
    throw "acemd.exe product version '$productVersion' does not match $Tag."
}

$notes = Join-Path $PSScriptRoot "../release-notes/$Tag.md"
if (!(Test-Path -LiteralPath $notes -PathType Leaf)) {
    $notes = Join-Path $PSScriptRoot '../release-notes/default.md'
}
gh release create $Tag $zip $checksum --verify-tag --title "acemd $Tag" --notes-file $notes
if ($LASTEXITCODE -ne 0) {
    throw "Could not publish $Tag on GitHub Releases."
}
