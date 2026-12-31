# The processes using the most memory, as a table
Get-Process | Sort-Object WorkingSet -Descending | Select-Object -First 5 Id, ProcessName, @{ n = "Memory (KiB)"; e = { $_.WorkingSet / 1kb } } | Format-Table -AutoSize
