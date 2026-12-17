param(
    [Parameter(Mandatory)][string]$Tag,
    [Parameter(Mandatory)][string]$Directory
)

$ErrorActionPreference = 'Stop'
if ($Tag -cnotmatch '\Av([0-9]+\.[0-9]+\.[0-9]+)\z') {
    throw "Invalid release tag '$Tag'. Expected vX.Y.Z."
}
$version = $Matches[1]
$packageName = "acemd-$version-windows-x64"
$zipName = "$packageName.zip"
$zip = Join-Path $Directory $zipName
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
    $exe = Join-Path (Resolve-Path -LiteralPath $Directory).Path 'acemd.exe'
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
