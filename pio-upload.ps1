param(
    [Parameter(Mandatory = $true)]
    [ValidateSet("development", "test", "production")]
    [string]$Flavor,

    [Parameter(Mandatory = $true)]
    [ValidateSet("single_node", "motion_sensor", "pixels_light")]
    [string]$DeviceType,

    [Parameter()]
    [string]$Port
)

$environment = switch ($DeviceType) {
    "single_node" { "driqon_$Flavor" }
    "motion_sensor" { "driqon_${Flavor}_motion_sensor" }
    "pixels_light" { "driqon_${Flavor}_pixels_light" }
}

Push-Location $PSScriptRoot
$portFile = Join-Path $env:TEMP ("driqon-upload-port-" + [guid]::NewGuid().ToString("N") + ".txt")
try {
    $provisionArgs = @("provision_esp_secret.py", "--flavor", $Flavor, "--port-output", $portFile)
    if ($Port) { $provisionArgs += @("--port", $Port) }
    & python @provisionArgs
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

    $uploadPort = $Port
    if (-not $uploadPort -and (Test-Path $portFile)) { $uploadPort = (Get-Content -Path $portFile -Raw).Trim() }

    $uploadArgs = @("run", "-e", $environment, "-t", "upload")
    if ($uploadPort) { $uploadArgs += @("--upload-port", $uploadPort) }
    & pio @uploadArgs
    exit $LASTEXITCODE
}
finally {
    if (Test-Path $portFile) { Remove-Item -LiteralPath $portFile -Force }
    Pop-Location
}
