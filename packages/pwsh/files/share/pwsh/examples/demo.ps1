# A tour of PowerShell on exs: run it with  pwsh /usr/share/pwsh/examples/demo.ps1
param([string]$Name = "exs")

Write-Host "Hello from PowerShell $($PSVersionTable.PSVersion) on $Name"

# Objects flow through the pipeline, not text
$files = Get-ChildItem /bin -File
"/bin holds $($files.Count) programs; the largest are:"
$files | Sort-Object Length -Descending | Select-Object -First 3 Name, Length | Format-Table

# Classes, hashtables and JSON
class Shape {
    [string]$Kind
    [double]$Size
    Shape([string]$kind, [double]$size) { $this.Kind = $kind; $this.Size = $size }
    [double] Area() { return $this.Kind -eq "square" ? $this.Size * $this.Size : [math]::PI * $this.Size * $this.Size }
}
$shapes = [Shape]::new("square", 2), [Shape]::new("circle", 1)
$shapes | ForEach-Object { "{0,-7} area {1:N2}" -f $_.Kind, $_.Area() }
$shapes | Group-Object Kind | ForEach-Object { @{ kind = $_.Name; count = $_.Count } } | ConvertTo-Json -Compress

# Native programs mix with cmdlets
$sys = uname
"uname says: $sys"
