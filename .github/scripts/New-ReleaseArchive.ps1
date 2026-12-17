$ErrorActionPreference = 'Stop'

$productVersion = (Get-Item -LiteralPath out/Release/acemd.exe).VersionInfo.ProductVersion
if ($productVersion -cnotmatch '\A([0-9]+\.[0-9]+\.[0-9]+)\.0\z') {
    throw "Unexpected acemd.exe product version '$productVersion'."
}
$version = $Matches[1]
$packageName = "acemd-$version-windows-x64"
cpack --config build-ci/CPackConfig.cmake -C Release -B out -D "CPACK_PACKAGE_FILE_NAME=$packageName"
if ($LASTEXITCODE -ne 0) {
    throw 'CPack could not create the Windows package.'
}

$zip = Get-Item -LiteralPath "out/$packageName.zip"
$sha256 = (Get-FileHash -LiteralPath $zip.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
Set-Content -LiteralPath "$($zip.FullName).sha256" -Encoding ascii -Value "$sha256  $($zip.Name)"
