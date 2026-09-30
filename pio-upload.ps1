param(
    [Parameter(Mandatory = $true)]
    [ValidateSet("development", "test", "production")]
    [string]$Flavor,

    [Parameter(Mandatory = $true)]
    [ValidateSet("single_node", "motion_sensor")]
    [string]$DeviceType
)

$environment = switch ($DeviceType) {
    "single_node" { "driqon_$Flavor" }
    "motion_sensor" { "driqon_${Flavor}_motion_sensor" }
}

Push-Location $PSScriptRoot
try {
    & pio run -e $environment -t upload
    exit $LASTEXITCODE
}
finally {
    Pop-Location
}
