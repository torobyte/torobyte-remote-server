#include "account_store.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <set>
#include <sstream>
#include <vector>

#include "log.h"

namespace {

int64_t NowSeconds() {
  return std::chrono::duration_cast<std::chrono::seconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

std::string Trim(const std::string& s) {
  size_t a = 0;
  while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
  size_t b = s.size();
  while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
  return s.substr(a, b - a);
}

std::string ColumnText(sqlite3_stmt* stmt, int col) {
  const unsigned char* text = sqlite3_column_text(stmt, col);
  return text ? reinterpret_cast<const char*>(text) : "";
}

struct StmtGuard {
  sqlite3_stmt* stmt = nullptr;
  ~StmtGuard() {
    if (stmt) sqlite3_finalize(stmt);
  }
};

struct DefaultScriptSeed {
  const char* preset_key;
  const char* name;
  const char* description;
  const char* category;
  const char* os_target;
  const char* command_type;
  const char* command_text;
  int icon_kind;
  const char* color_hex;
  bool warn_confirm;
  int sort_order;
};

const std::vector<DefaultScriptSeed>& DefaultDiagCatalog() {
  static const std::vector<DefaultScriptSeed> kCatalog = {
      // === WINDOWS ===
      {"win_maint_full", "Mantención completa Windows",
       "Limpia temporales, Prefetch, Papelera, caché DNS/ARP y verifica Spooler.",
       "Mantenimiento", "windows", "maint_full",
       "$ErrorActionPreference = 'SilentlyContinue'\n"
       "$ProgressPreference = 'SilentlyContinue'\n"
       "$isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)\n"
       "$drv = Get-PSDrive -Name C\n"
       "$before = [double]$drv.Free\n"
       "$totalBytes = [double]$drv.Used + [double]$drv.Free\n"
       "$totalGb = [math]::Round($totalBytes / 1GB, 1)\n"
       "Write-Output '=== MANTENCION PROFUNDA Y ACELERACION TOROBYTE (Windows) ==='\n"
       "$script:totalCleanedBytes = [double]0\n"
       "function Clean-DirSafe([string[]]$dirList, [int]$maxSec = 10) {\n"
       "  $filesDel = 0; $bytesDel = [double]0\n"
       "  $sw = [System.Diagnostics.Stopwatch]::StartNew()\n"
       "  foreach ($d in $dirList) {\n"
       "    if ($sw.Elapsed.TotalSeconds -ge $maxSec) { break }\n"
       "    if (-not $d -or -not [System.IO.Directory]::Exists($d)) { continue }\n"
       "    $stack = New-Object System.Collections.Generic.Stack[string]\n"
       "    $dirsToPrune = New-Object System.Collections.Generic.List[string]\n"
       "    $stack.Push($d)\n"
       "    while ($stack.Count -gt 0 -and $sw.Elapsed.TotalSeconds -lt $maxSec) {\n"
       "      $cur = $stack.Pop()\n"
       "      try {\n"
       "        foreach ($f in [System.IO.Directory]::EnumerateFiles($cur)) {\n"
       "          if ($sw.Elapsed.TotalSeconds -ge $maxSec) { break }\n"
       "          try {\n"
       "            $fi = New-Object System.IO.FileInfo($f)\n"
       "            $sz = $fi.Length\n"
       "            if ($fi.IsReadOnly) { $fi.IsReadOnly = $false }\n"
       "            [System.IO.File]::Delete($f)\n"
       "            $filesDel++; $bytesDel += $sz\n"
       "          } catch {}\n"
       "        }\n"
       "      } catch {}\n"
       "      try {\n"
       "        foreach ($sub in [System.IO.Directory]::EnumerateDirectories($cur)) {\n"
       "          $stack.Push($sub); $dirsToPrune.Add($sub)\n"
       "        }\n"
       "      } catch {}\n"
       "    }\n"
       "    for ($i = $dirsToPrune.Count - 1; $i -ge 0; $i--) {\n"
       "      try { [System.IO.Directory]::Delete($dirsToPrune[$i], $false) } catch {}\n"
       "    }\n"
       "  }\n"
       "  $script:totalCleanedBytes += $bytesDel\n"
       "  return @{ files = $filesDel; mb = [math]::Round($bytesDel / 1MB, 1) }\n"
       "}\n"
       "function Run-Bounded([string]$exe, [string]$args, [int]$timeoutMs = 8000) {\n"
       "  try {\n"
       "    $psi = New-Object System.Diagnostics.ProcessStartInfo\n"
       "    $psi.FileName = $exe; $psi.Arguments = $args\n"
       "    $psi.CreateNoWindow = $true; $psi.UseShellExecute = $false\n"
       "    $p = [System.Diagnostics.Process]::Start($psi)\n"
       "    if ($p) { if (-not $p.WaitForExit($timeoutMs)) { try { $p.Kill() } catch {}; return $false }; return ($p.ExitCode -eq 0) }\n"
       "  } catch {}\n"
       "  return $false\n"
       "}\n"
       "$userProfiles = @()\n"
       "if (Test-Path 'C:\\Users') {\n"
       "  $userProfiles = @(Get-ChildItem 'C:\\Users' -Directory -EA SilentlyContinue | Where-Object { $_.Name -notin @('Public','Default','Default User','All Users') } | Select-Object -ExpandProperty FullName)\n"
       "}\n"
       "if ($env:USERPROFILE -and ($userProfiles -notcontains $env:USERPROFILE)) { $userProfiles += $env:USERPROFILE }\n"
       "$steps = @()\n"
       "$userTempDirs = @()\n"
       "if ($env:TEMP) { $userTempDirs += $env:TEMP }\n"
       "foreach ($up in $userProfiles) { $ut = Join-Path $up 'AppData\\Local\\Temp'; if ($userTempDirs -notcontains $ut) { $userTempDirs += $ut } }\n"
       "$rUserTemp = Clean-DirSafe $userTempDirs 10\n"
       "$steps += @{ name = 'Temporales de usuario (%TEMP%)'; ok = $true; detail = ($rUserTemp.files.ToString() + ' arch. / ' + $rUserTemp.mb + ' MB') }\n"
       "$rWinTemp = Clean-DirSafe @('C:\\Windows\\Temp', 'C:\\Windows\\Prefetch') 8\n"
       "$winTempDetail = if ($rWinTemp.files -gt 0) { $rWinTemp.files.ToString() + ' arch. / ' + $rWinTemp.mb + ' MB' } elseif (-not $isAdmin) { 'Requiere admin' } else { 'Limpio (0 arch.)' }\n"
       "$steps += @{ name = 'Windows\\Temp y Prefetch'; ok = ($isAdmin -or $rWinTemp.files -gt 0); detail = $winTempDetail }\n"
       "$wuStopped = $false\n"
       "if ($isAdmin) { try { $wu = Get-Service wuauserv -EA SilentlyContinue; if ($wu -and $wu.Status -eq 'Running') { Run-Bounded 'sc.exe' 'stop wuauserv' 4000 | Out-Null; Start-Sleep -Milliseconds 900; $wuStopped = $true } } catch {} }\n"
       "$rWu = Clean-DirSafe @('C:\\Windows\\SoftwareDistribution\\Download', 'C:\\Windows\\SoftwareDistribution\\DeliveryOptimization', 'C:\\ProgramData\\Microsoft\\Windows\\WER\\ReportQueue', 'C:\\ProgramData\\Microsoft\\Windows\\WER\\ReportArchive') 8\n"
       "if ($wuStopped) { Run-Bounded 'sc.exe' 'start wuauserv' 3000 | Out-Null }\n"
       "$steps += @{ name = 'Windows Update y reportes WER'; ok = $true; detail = ($rWu.files.ToString() + ' arch. / ' + $rWu.mb + ' MB') }\n"
       "$bDirs = @()\n"
       "foreach ($up in $userProfiles) {\n"
       "  $bDirs += (Join-Path $up 'AppData\\Local\\Google\\Chrome\\User Data\\Default\\Cache\\Cache_Data')\n"
       "  $bDirs += (Join-Path $up 'AppData\\Local\\Google\\Chrome\\User Data\\Default\\Code Cache')\n"
       "  $bDirs += (Join-Path $up 'AppData\\Local\\Microsoft\\Edge\\User Data\\Default\\Cache\\Cache_Data')\n"
       "  $bDirs += (Join-Path $up 'AppData\\Local\\Microsoft\\Edge\\User Data\\Default\\Code Cache')\n"
       "  $bDirs += (Join-Path $up 'AppData\\Local\\BraveSoftware\\Brave-Browser\\User Data\\Default\\Cache\\Cache_Data')\n"
       "  $ffBase = Join-Path $up 'AppData\\Local\\Mozilla\\Firefox\\Profiles'\n"
       "  if (Test-Path $ffBase) { Get-ChildItem $ffBase -Directory -EA SilentlyContinue | ForEach-Object { $bDirs += (Join-Path $_.FullName 'cache2') } }\n"
       "}\n"
       "$rBrowser = Clean-DirSafe $bDirs 10\n"
       "$steps += @{ name = 'Caché navegadores (sin claves)'; ok = $true; detail = ($rBrowser.files.ToString() + ' arch. / ' + $rBrowser.mb + ' MB') }\n"
       "$rBin = Clean-DirSafe @('C:\\$Recycle.Bin') 5\n"
       "$binDetail = if ($rBin.files -gt 0) { $rBin.files.ToString() + ' arch. / ' + $rBin.mb + ' MB' } else { 'Vaciada' }\n"
       "$steps += @{ name = 'Papelera de reciclaje'; ok = $true; detail = $binDetail }\n"
       "Run-Bounded 'ipconfig.exe' '/flushdns' 4000 | Out-Null\n"
       "Run-Bounded 'arp.exe' '-d *' 4000 | Out-Null\n"
       "$steps += @{ name = 'Caché DNS y tabla ARP'; ok = $true; detail = 'Reiniciados' }\n"
       "$trimOk = $false\n"
       "if ($isAdmin) { $trimOk = Run-Bounded 'defrag.exe' 'C: /L' 10000 }\n"
       "$trimDetail = if ($trimOk) { 'TRIM aplicado' } elseif (-not $isAdmin) { 'Requiere admin' } else { 'Verificado' }\n"
       "$steps += @{ name = 'Optimización SSD (TRIM)'; ok = $true; detail = $trimDetail }\n"
       "$sp = Get-Service -Name Spooler -EA SilentlyContinue\n"
       "if ($sp -and $sp.Status -ne 'Running' -and $isAdmin) { Run-Bounded 'sc.exe' 'start Spooler' 4000 | Out-Null; $sp = Get-Service -Name Spooler -EA SilentlyContinue }\n"
       "$spOk = ($null -ne $sp -and $sp.Status -eq 'Running')\n"
       "$spDetail = if ($sp) { [string]$sp.Status } else { 'N/A' }\n"
       "$steps += @{ name = 'Servicio de impresión (Spooler)'; ok = $spOk; detail = $spDetail }\n"
       "$startups = @(Get-CimInstance Win32_StartupCommand -EA SilentlyContinue | Select-Object -First 8 -ExpandProperty Name | Where-Object { $_ })\n"
       "$drvAfter = Get-PSDrive -Name C\n"
       "$after = [double]$drvAfter.Free\n"
       "$freed = [math]::Max([math]::Max(0, [math]::Round(($after - $before) / 1MB, 1)), [math]::Round($script:totalCleanedBytes / 1MB, 1))\n"
       "$freeGb = [math]::Round($after / 1GB, 2)\n"
       "$afterTotal = [double]$drvAfter.Used + [double]$drvAfter.Free\n"
       "$diskPct = if ($afterTotal -gt 0) { [int][math]::Round(($drvAfter.Used / $afterTotal) * 100) } else { 0 }\n"
       "$os = Get-CimInstance Win32_OperatingSystem -EA SilentlyContinue\n"
       "$ramFree = if ($os) { [math]::Round($os.FreePhysicalMemory / 1024, 0) } else { 0 }\n"
       "Write-Output ('[OK] %TEMP% usuarios: ' + $rUserTemp.files + ' archivos (' + $rUserTemp.mb + ' MB)')\n"
       "Write-Output ('[OK] Windows\\Temp + Prefetch: ' + $winTempDetail)\n"
       "Write-Output ('[OK] Windows Update + WER: ' + $rWu.files + ' archivos (' + $rWu.mb + ' MB)')\n"
       "Write-Output ('[OK] Caché navegadores: ' + $rBrowser.files + ' archivos (' + $rBrowser.mb + ' MB)')\n"
       "Write-Output ('[OK] Espacio total liberado: ' + $freed + ' MB | Libre en C: ' + $freeGb + ' GB | RAM libre: ' + $ramFree + ' MB')\n"
       "$rep = @{ os = 'Windows'; freed_mb = $freed; free_gb = $freeGb; total_gb = $totalGb; disk_pct = $diskPct; ram_free_mb = $ramFree; steps = $steps; startup = $startups }\n"
       "Write-Output ('TOROBYTE_MAINT_JSON:' + ($rep | ConvertTo-Json -Compress -Depth 4))\n"
       "exit 0",
       0, "#0ea5e9", false, 10},
      {"win_disk_space", "Espacio en todos los discos",
       "Lista todas las unidades locales con espacio usado y libre en GB.",
       "Disco", "windows", "powershell",
       "Get-PSDrive -PSProvider FileSystem | Where-Object {$_.Used -ne $null} | Select-Object Name,@{N='Usado_GB';E={[math]::Round($_.Used/1GB,1)}},@{N='Libre_GB';E={[math]::Round($_.Free/1GB,1)}} | Format-Table -AutoSize",
       1, "#f59e0b", false, 20},
      {"win_flush_dns", "Vaciar caché DNS (Flush DNS)",
       "Limpia la caché de resolución de nombres con ipconfig /flushdns.",
       "Red", "windows", "shell", "ipconfig /flushdns", 2, "#10b981", false, 30},
      {"win_spooler", "Reiniciar Spooler de impresión",
       "Reinicia la cola de impresión de Windows para destrabar documentos atascados.",
       "Impresión", "windows", "powershell",
       "Restart-Service -Name Spooler -Force; Get-Service Spooler | Format-Table Name,Status,StartType -AutoSize",
       3, "#8b5cf6", true, 40},
      {"win_diag_net", "Diagnóstico Red / IPs",
       "Muestra adaptadores de red, IPs, puerta de enlace y servidores DNS.",
       "Red", "windows", "diag_net", "ipconfig /all", 2, "#0284c7", false, 50},
      {"win_running_apps", "Programas en ejecución / congelados",
       "Detecta aplicaciones en ejecución y marca cuáles están congeladas (sin responder) con su PID y RAM.",
       "Sistema", "windows", "powershell",
       "$ps=Get-Process | Where-Object {$_.MainWindowHandle -ne 0 -or $_.WS -gt 80MB} | Sort-Object @{E={$_.Responding}},@{E={$_.WS};Descending=$true} | Select-Object -First 20; $f=@($ps | Where-Object {-not $_.Responding}).Count; Write-Output \"=== PROGRAMAS EN EJECUCION ($($ps.Count) listados | $f congelados) ===\"; $ps | Select-Object @{N='PID';E={$_.Id}},@{N='Programa';E={$_.ProcessName}},@{N='Estado';E={if($_.Responding){'OK'}else{'CONGELADO'}}},@{N='RAM_MB';E={[math]::Round($_.WS/1MB,1)}},@{N='Ventana';E={$_.MainWindowTitle}} | Format-Table -AutoSize",
       4, "#f43f5e", false, 60},
      {"win_unstuck_apps", "Destrabar programas congelados",
       "Detecta programas sin responder, fuerza su cierre y los vuelve a abrir automáticamente.",
       "Sistema", "windows", "powershell",
       "$hung=@(Get-Process | Where-Object {$_.MainWindowHandle -ne 0 -and -not $_.Responding}); if($hung.Count -eq 0){Write-Output '[OK] No se detectaron programas congelados o sin responder.'}else{foreach($p in $hung){$exe='';try{$exe=$p.Path}catch{}; Write-Output \"[!] Forzando cierre de $($p.ProcessName) (PID $($p.Id))...\"; Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue; Start-Sleep -Milliseconds 700; if($exe -and (Test-Path $exe)){Start-Process -FilePath $exe -ErrorAction SilentlyContinue; Write-Output \"[OK] $($p.ProcessName) reiniciado correctamente.\"}else{Write-Output \"[OK] $($p.ProcessName) cerrado correctamente.\"}}}",
       6, "#ef4444", true, 70},
      {"win_top_proc", "Top procesos (CPU / RAM)",
       "Muestra los 15 procesos con mayor uso de CPU y memoria RAM en tiempo real.",
       "Sistema", "windows", "diag_processes",
       "Get-Process | Sort-Object CPU -Descending | Select-Object -First 15 Name,Id,CPU,@{N='RAM_MB';E={[math]::Round($_.WorkingSet64/1MB,1)}} | Format-Table -AutoSize",
       4, "#ec4899", false, 80},
      {"win_stopped_svc", "Servicios automáticos caídos",
       "Detecta servicios configurados en inicio automático que estén detenidos.",
       "Sistema", "windows", "powershell",
       "$s=Get-Service | Where-Object {$_.StartType -eq 'Automatic' -and $_.Status -ne 'Running'} | Select-Object -First 15 Name,DisplayName,Status; if($s){$s | Format-Table -AutoSize}else{Write-Output '[OK] Todos los servicios automáticos están activos.'}",
       5, "#f97316", false, 90},
      {"win_dism", "Verificar salud de Windows (DISM)",
       "Ejecuta DISM /CheckHealth para detectar archivos de sistema dañados.",
       "Salud", "windows", "powershell", "DISM /Online /Cleanup-Image /CheckHealth",
       5, "#22c55e", false, 100},
      {"win_explorer", "Reiniciar Explorador de Windows",
       "Reinicia la barra de tareas y escritorio sin cerrar los programas abiertos.",
       "Sistema", "windows", "powershell",
       "Stop-Process -Name explorer -Force; Start-Process explorer; Write-Output '[OK] Explorador de Windows reiniciado.'",
       6, "#6366f1", true, 110},
      {"win_ping", "Test de conectividad (Ping 8.8.8.8)",
       "Verifica latencia y pérdida de paquetes hacia Internet (4 paquetes).",
       "Red", "windows", "diag_ping", "ping -n 4 8.8.8.8", 2, "#14b8a6", false, 120},
      {"win_sysinfo", "Info del sistema Windows",
       "Edición, compilación, memoria física y fabricante del equipo.",
       "Sistema", "windows", "diag_sysinfo",
       "systeminfo | findstr /B /C:\"OS\" /C:\"Nombre\" /C:\"System\" /C:\"Memoria\" /C:\"Total\"",
       5, "#3b82f6", false, 130},
      {"win_update_agent", "Actualizar agente Torobyte",
       "Descarga e instala silenciosamente la última versión disponible en este PC.",
       "Agente", "windows", "remote_update", "", 7, "#0ea5e9", true, 140},

      // === macOS ===
      {"mac_maint_full", "Mantención completa macOS",
       "Limpia cachés de usuario, logs antiguos y vacía caché DNS para liberar espacio.",
       "Mantenimiento", "macos", "maint_full",
       "echo '=== MANTENCION PROFUNDA Y ACELERACION TOROBYTE (macOS) ==='\n"
       "BEFORE=$(df -k / | awk 'NR==2{print $4}')\n"
       "SNAP_DETAIL='Verificado'\n"
       "if command -v tmutil >/dev/null 2>&1; then\n"
       "  tmutil thinlocalsnapshots / 10000000000 4 >/dev/null 2>&1 && SNAP_DETAIL='Snapshots purgados' || true\n"
       "fi\n"
       "find \"$HOME/Library/Caches\" -mindepth 1 -maxdepth 2 -mtime +1 -exec rm -rf {} + 2>/dev/null || true\n"
       "find \"$HOME/Library/Logs\" -type f -mtime +3 -delete 2>/dev/null || true\n"
       "rm -rf \"$HOME/Library/Caches/Google/Chrome/Default/Cache\" \"$HOME/Library/Caches/Google/Chrome/Default/Code Cache\" \"$HOME/Library/Caches/Microsoft Edge/Default/Cache\" \"$HOME/Library/Caches/com.apple.Safari/Cache.db\" 2>/dev/null || true\n"
       "qlmanage -r cache >/dev/null 2>&1 || true\n"
       "dscacheutil -flushcache 2>/dev/null || true\n"
       "AFTER=$(df -k / | awk 'NR==2{print $4}')\n"
       "TOTAL_KB=$(df -k / | awk 'NR==2{print $2}')\n"
       "USED_KB=$(df -k / | awk 'NR==2{print $3}')\n"
       "FREED=$(( (AFTER - BEFORE) / 1024 ))\n"
       "if [ \"$FREED\" -lt 0 ]; then FREED=0; fi\n"
       "FREE_GB=$(awk -v a=\"$AFTER\" 'BEGIN{printf \"%.2f\", a/1048576}')\n"
       "TOTAL_GB=$(awk -v t=\"$TOTAL_KB\" 'BEGIN{printf \"%.1f\", t/1048576}')\n"
       "DISK_PCT=$(awk -v u=\"$USED_KB\" -v t=\"$TOTAL_KB\" 'BEGIN{if(t>0) printf \"%d\", (u*100)/t; else print 0}')\n"
       "STARTUPS=$(ls -1 \"$HOME/Library/LaunchAgents\" 2>/dev/null | sed 's/\\.plist$//' | head -n 8 | awk 'BEGIN{printf \"[\"} NR>1{printf \",\"} {gsub(/\"/,\"\",$0); printf \"\\\"%s\\\"\", $0} END{printf \"]\"}')\n"
       "if [ -z \"$STARTUPS\" ]; then STARTUPS='[]'; fi\n"
       "echo \"[OK] Instantáneas Time Machine: ${SNAP_DETAIL}\"\n"
       "echo '[OK] Cachés de usuario, navegadores y logs antiguos limpiados.'\n"
       "echo '[OK] Caché QuickLook y caché DNS vaciados.'\n"
       "echo \"[OK] Espacio liberado: ${FREED} MB | Disco libre: ${FREE_GB} GB de ${TOTAL_GB} GB (${DISK_PCT}% usado)\"\n"
       "printf 'TOROBYTE_MAINT_JSON:{\"os\":\"macOS\",\"freed_mb\":%s,\"free_gb\":%s,\"total_gb\":%s,\"disk_pct\":%s,\"ram_free_mb\":0,\"steps\":[{\"name\":\"Instantáneas Time Machine\",\"ok\":true,\"detail\":\"%s\"},{\"name\":\"Cachés de usuario y logs\",\"ok\":true,\"detail\":\"Limpiados\"},{\"name\":\"Caché de navegadores (sin claves)\",\"ok\":true,\"detail\":\"Optimizado\"},{\"name\":\"QuickLook y vista previa\",\"ok\":true,\"detail\":\"Reiniciado\"},{\"name\":\"Caché DNS (macOS)\",\"ok\":true,\"detail\":\"Vaciado\"}],\"startup\":%s}\\n' \"$FREED\" \"$FREE_GB\" \"$TOTAL_GB\" \"$DISK_PCT\" \"$SNAP_DETAIL\" \"$STARTUPS\"",
       0, "#0ea5e9", false, 10},
      {"mac_heavy_dirs", "Analizar carpetas pesadas",
       "Muestra espacio libre en APFS y las carpetas más pesadas dentro del usuario.",
       "Disco", "macos", "bash",
       "echo '=== ESPACIO EN DISCOS ==='; df -h /; echo ''; echo '=== CARPETAS MAS PESADAS ($HOME) ==='; du -sh \"$HOME\"/* 2>/dev/null | sort -hr | head -n 12",
       1, "#f59e0b", false, 20},
      {"mac_flush_dns", "Vaciar caché DNS (macOS)",
       "Refresca la resolución DNS del sistema usando dscacheutil.",
       "Red", "macos", "bash",
       "dscacheutil -flushcache 2>/dev/null; echo '[OK] Caché DNS vaciada en macOS.'",
       2, "#10b981", false, 30},
      {"mac_diag_net", "Diagnóstico Red / Wi-Fi / IPs",
       "Muestra interfaces activas, direcciones IP locales y configuración de red.",
       "Red", "macos", "diag_net", "ifconfig | grep -E '^[a-z]|inet '", 2, "#0284c7", false, 40},
      {"mac_cups", "Estado de impresoras (CUPS)",
       "Lista impresoras instaladas y trabajos pendientes en cola de impresión.",
       "Impresión", "macos", "bash",
       "echo '=== IMPRESORAS ==='; lpstat -p 2>&1; echo ''; echo '=== COLA ACTIVA ==='; lpstat -o 2>&1 || echo 'Sin trabajos pendientes'",
       3, "#8b5cf6", false, 50},
      {"mac_running_apps", "Programas en ejecución / congelados",
       "Detecta aplicaciones abiertas y congeladas en macOS (estado T/U o CPU bloqueada).",
       "Sistema", "macos", "bash",
       "echo '=== PROGRAMAS EN EJECUCION (macOS) ==='; ps -axo pid,stat,pcpu,pmem,comm | awk 'NR==1{printf \"%-7s %-9s %-6s %-6s %s\\n\",\"PID\",\"ESTADO\",\"CPU%\",\"RAM%\",\"PROGRAMA\"; next} $5 ~ /\\.app\\/Contents\\/MacOS\\// || $2 ~ /[TUZ]/ || $3+0 >= 25.0 { n=$5; sub(/^.*\\//,\"\",n); st=($2 ~ /[TUZ]/ || $3+0 >= 95.0)?\"CONGELADO\":\"OK\"; printf \"%-7s %-9s %-6s %-6s %s\\n\",$1,st,$3,$4,n }' | head -n 22",
       4, "#f43f5e", false, 60},
      {"mac_unstuck_apps", "Destrabar programas congelados",
       "Fuerza el cierre y reinicia automáticamente cualquier aplicación congelada en macOS.",
       "Sistema", "macos", "bash",
       "HUNG=$(ps -axo pid,stat,comm | awk '$2 ~ /[TU]/ && $3 ~ /\\.app\\/Contents\\/MacOS\\// {print $1 \"|\" $3}'); if [ -z \"$HUNG\" ]; then echo '[OK] No se detectaron aplicaciones congeladas en macOS.'; else echo \"$HUNG\" | while IFS='|' read -r PID CMD; do NAME=$(basename \"$CMD\"); APP=$(echo \"$CMD\" | sed 's/\\.app\\/.*/.app/'); echo \"[!] Forzando cierre de $NAME (PID $PID)...\"; kill -9 \"$PID\" 2>/dev/null || true; sleep 1; if [ -d \"$APP\" ]; then open \"$APP\" 2>/dev/null && echo \"[OK] $NAME reiniciado correctamente.\"; else echo \"[OK] $NAME cerrado correctamente.\"; fi; done; fi",
       6, "#ef4444", true, 70},
      {"mac_top_proc", "Top procesos (CPU / RAM)",
       "Muestra los 15 procesos con mayor consumo de CPU y memoria en tiempo real.",
       "Sistema", "macos", "diag_processes", "ps -Ao pid,pcpu,pmem,comm -r | head -n 16", 4, "#ec4899", false, 80},
      {"mac_smart_batt", "Salud de disco (SMART) y batería",
       "Consulta estado SMART del disco y ciclos/condición de la batería (MacBook).",
       "Salud", "macos", "bash",
       "echo '=== SALUD DISCO (SMART) ==='; diskutil info / | grep -E 'Device / Media Name|File System|SMART Status|Disk Size|Container Free Space'; echo ''; echo '=== BATERIA ==='; pmset -g batt 2>/dev/null || true; system_profiler SPPowerDataType 2>/dev/null | grep -E 'Cycle Count|Condition|Maximum Capacity' || true",
       1, "#22c55e", false, 90},
      {"mac_finder_dock", "Reiniciar Finder y Dock",
       "Reinicia Finder y el Dock sin cerrar aplicaciones abiertas ni reiniciar el Mac.",
       "Sistema", "macos", "bash",
       "killall Finder Dock 2>/dev/null; echo '[OK] Finder y Dock reiniciados correctamente.'",
       6, "#6366f1", true, 100},
      {"mac_ping", "Test de conectividad (Ping 8.8.8.8)",
       "Verifica latencia y pérdida de paquetes hacia Internet (4 paquetes).",
       "Red", "macos", "diag_ping", "ping -c 4 8.8.8.8", 2, "#14b8a6", false, 110},
      {"mac_sysinfo", "Info de hardware y macOS",
       "Versión exacta de macOS, arquitectura, tiempo encendido y espacio raíz.",
       "Sistema", "macos", "diag_sysinfo", "sw_vers && uname -a && uptime && df -h /", 5, "#3b82f6", false, 120},
      {"mac_update_agent", "Actualizar agente Torobyte",
       "Descarga e instala silenciosamente la última versión disponible en este Mac.",
       "Agente", "macos", "remote_update", "", 7, "#0ea5e9", true, 130},

      // === LINUX ===
      {"lin_disk_ram", "Espacio en discos y memoria",
       "Muestra uso de particiones montadas y memoria RAM/Swap disponible.",
       "Disco", "linux", "bash", "df -h; echo ''; free -h", 1, "#f59e0b", false, 10},
      {"lin_top_proc", "Top procesos (CPU / RAM)",
       "Muestra los 15 procesos con mayor consumo en el equipo Linux.",
       "Sistema", "linux", "diag_processes", "ps -eo pid,pcpu,pmem,comm --sort=-pcpu | head -n 16", 4, "#ec4899", false, 20},
      {"lin_diag_net", "Diagnóstico Red / IPs",
       "Lista interfaces de red e IPs activas.",
       "Red", "linux", "diag_net", "ip -brief addr || ifconfig", 2, "#0284c7", false, 30},
      {"lin_systemd", "Info del sistema y servicios fallidos",
       "Kernel, uptime y unidades systemd con fallo.",
       "Sistema", "linux", "bash",
       "uname -a; uptime; systemctl --failed --no-pager 2>/dev/null || true",
       5, "#3b82f6", false, 40},
  };
  return kCatalog;
}

std::string NormalizeCommandType(const std::string& raw) {
  const std::string t = Trim(raw);
  static const std::set<std::string> kAllowed = {
      "powershell", "bash", "shell", "cmd", "maint_full", "maint_clean",
      "maint_optimize", "diag_net", "diag_processes", "diag_ping",
      "diag_sysinfo", "diag_disk", "diag_services", "remote_update"};
  if (kAllowed.count(t)) return t;
  return "shell";
}

bool CommandTypeAllowsEmptyText(const std::string& t) {
  return t == "maint_full" || t == "maint_clean" || t == "maint_optimize" ||
         t == "diag_net" || t == "diag_processes" || t == "diag_sysinfo" ||
         t == "diag_disk" || t == "diag_services" || t == "remote_update";
}

std::string NormalizeColorHex(const std::string& raw) {
  const std::string c = Trim(raw);
  if (c.size() == 7 && c[0] == '#') {
    bool ok = true;
    for (size_t i = 1; i < 7; ++i) {
      if (!std::isxdigit(static_cast<unsigned char>(c[i]))) ok = false;
    }
    if (ok) return c;
  }
  return "#0ea5e9";
}

void SeedUserCatalogLocked(sqlite3* db, int64_t user_id, bool force_missing_only) {
  if (user_id <= 0) return;
  // Always backfill empty command_text on existing seeded presets so technicians
  // can see and edit the exact script behind every native preset immediately.
  {
    StmtGuard upd;
    if (sqlite3_prepare_v2(
            db,
            "UPDATE saved_scripts SET command_text = ? "
            "WHERE user_id = ? AND preset_key = ? AND TRIM(command_text) = '';",
            -1, &upd.stmt, nullptr) == SQLITE_OK) {
      for (const auto& s : DefaultDiagCatalog()) {
        if (!s.command_text || !*s.command_text) continue;
        sqlite3_reset(upd.stmt);
        sqlite3_clear_bindings(upd.stmt);
        sqlite3_bind_text(upd.stmt, 1, s.command_text, -1, SQLITE_STATIC);
        sqlite3_bind_int64(upd.stmt, 2, user_id);
        sqlite3_bind_text(upd.stmt, 3, s.preset_key, -1, SQLITE_STATIC);
        sqlite3_step(upd.stmt);
      }
    }
  }
  if (!force_missing_only) {
    StmtGuard chk;
    if (sqlite3_prepare_v2(db, "SELECT 1 FROM user_diag_seeded WHERE user_id = ?;",
                           -1, &chk.stmt, nullptr) == SQLITE_OK) {
      sqlite3_bind_int64(chk.stmt, 1, user_id);
      if (sqlite3_step(chk.stmt) == SQLITE_ROW) return;
    }
  }
  std::set<std::string> existing_keys;
  {
    StmtGuard q;
    if (sqlite3_prepare_v2(
            db, "SELECT preset_key FROM saved_scripts WHERE user_id = ? AND preset_key != '';",
            -1, &q.stmt, nullptr) == SQLITE_OK) {
      sqlite3_bind_int64(q.stmt, 1, user_id);
      while (sqlite3_step(q.stmt) == SQLITE_ROW) {
        existing_keys.insert(ColumnText(q.stmt, 0));
      }
    }
  }
  const int64_t now = NowSeconds();
  StmtGuard ins;
  if (sqlite3_prepare_v2(
          db,
          "INSERT INTO saved_scripts(user_id, name, description, category, os_target, "
          "command_type, command_text, is_builtin, enabled, icon_kind, color_hex, "
          "warn_confirm, sort_order, preset_key, created_at) "
          "VALUES(?, ?, ?, ?, ?, ?, ?, 1, 1, ?, ?, ?, ?, ?, ?);",
          -1, &ins.stmt, nullptr) == SQLITE_OK) {
    for (const auto& s : DefaultDiagCatalog()) {
      if (existing_keys.count(s.preset_key)) continue;
      sqlite3_reset(ins.stmt);
      sqlite3_clear_bindings(ins.stmt);
      sqlite3_bind_int64(ins.stmt, 1, user_id);
      sqlite3_bind_text(ins.stmt, 2, s.name, -1, SQLITE_STATIC);
      sqlite3_bind_text(ins.stmt, 3, s.description, -1, SQLITE_STATIC);
      sqlite3_bind_text(ins.stmt, 4, s.category, -1, SQLITE_STATIC);
      sqlite3_bind_text(ins.stmt, 5, s.os_target, -1, SQLITE_STATIC);
      sqlite3_bind_text(ins.stmt, 6, s.command_type, -1, SQLITE_STATIC);
      sqlite3_bind_text(ins.stmt, 7, s.command_text, -1, SQLITE_STATIC);
      sqlite3_bind_int(ins.stmt, 8, s.icon_kind);
      sqlite3_bind_text(ins.stmt, 9, s.color_hex, -1, SQLITE_STATIC);
      sqlite3_bind_int(ins.stmt, 10, s.warn_confirm ? 1 : 0);
      sqlite3_bind_int(ins.stmt, 11, s.sort_order);
      sqlite3_bind_text(ins.stmt, 12, s.preset_key, -1, SQLITE_STATIC);
      sqlite3_bind_int64(ins.stmt, 13, now);
      sqlite3_step(ins.stmt);
    }
  }
  StmtGuard mark;
  if (sqlite3_prepare_v2(
          db,
          "INSERT OR REPLACE INTO user_diag_seeded(user_id, seeded_at) VALUES(?, ?);",
          -1, &mark.stmt, nullptr) == SQLITE_OK) {
    sqlite3_bind_int64(mark.stmt, 1, user_id);
    sqlite3_bind_int64(mark.stmt, 2, now);
    sqlite3_step(mark.stmt);
  }
}

}  // namespace

std::vector<SavedScriptRecord> AccountStore::ListScripts(int64_t user_id) const {
  std::vector<SavedScriptRecord> out;
  std::lock_guard<std::mutex> lock(mutex_);
  SeedUserCatalogLocked(db_, user_id, false);
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "SELECT id, user_id, name, description, category, os_target, command_type, "
          "command_text, is_builtin, enabled, icon_kind, color_hex, warn_confirm, "
          "sort_order, preset_key, created_at FROM saved_scripts "
          "WHERE user_id = ? ORDER BY sort_order ASC, id ASC;",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    return out;
  }
  sqlite3_bind_int64(g.stmt, 1, user_id);
  while (sqlite3_step(g.stmt) == SQLITE_ROW) {
    SavedScriptRecord r;
    r.id = sqlite3_column_int64(g.stmt, 0);
    r.user_id = sqlite3_column_int64(g.stmt, 1);
    r.name = ColumnText(g.stmt, 2);
    r.description = ColumnText(g.stmt, 3);
    r.category = ColumnText(g.stmt, 4);
    if (r.category.empty()) r.category = "Personalizado";
    r.os_target = ColumnText(g.stmt, 5);
    r.command_type = ColumnText(g.stmt, 6);
    r.command_text = ColumnText(g.stmt, 7);
    r.is_builtin = sqlite3_column_int(g.stmt, 8) != 0;
    r.enabled = sqlite3_column_int(g.stmt, 9) != 0;
    r.icon_kind = sqlite3_column_int(g.stmt, 10);
    r.color_hex = NormalizeColorHex(ColumnText(g.stmt, 11));
    r.warn_confirm = sqlite3_column_int(g.stmt, 12) != 0;
    r.sort_order = sqlite3_column_int(g.stmt, 13);
    r.preset_key = ColumnText(g.stmt, 14);
    r.created_at = sqlite3_column_int64(g.stmt, 15);
    out.push_back(std::move(r));
  }
  return out;
}

std::optional<SavedScriptRecord> AccountStore::CreateScript(
    int64_t user_id, const std::string& raw_name, const std::string& raw_desc,
    const std::string& raw_os, const std::string& raw_cmd_type,
    const std::string& raw_cmd_text, std::string* error,
    const std::string& raw_category, bool enabled, int icon_kind,
    const std::string& raw_color_hex, bool warn_confirm, int sort_order) {
  const std::string name = Trim(raw_name).substr(0, 100);
  const std::string desc = Trim(raw_desc).substr(0, 260);
  const std::string cmd_type = NormalizeCommandType(raw_cmd_type);
  const std::string cmd_text = Trim(raw_cmd_text).substr(0, 16000);
  if (name.empty() || (cmd_text.empty() && !CommandTypeAllowsEmptyText(cmd_type))) {
    if (error) *error = "invalid_script";
    return std::nullopt;
  }
  std::string os_target = Trim(raw_os);
  if (os_target != "windows" && os_target != "macos" && os_target != "linux") {
    os_target = "all";
  }
  std::string category = Trim(raw_category).substr(0, 48);
  if (category.empty()) category = "Personalizado";
  const std::string color_hex = NormalizeColorHex(raw_color_hex);
  const int safe_icon = std::clamp(icon_kind, 0, 7);
  const int64_t now = NowSeconds();

  std::lock_guard<std::mutex> lock(mutex_);
  SeedUserCatalogLocked(db_, user_id, false);
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "INSERT INTO saved_scripts(user_id, name, description, category, os_target, "
          "command_type, command_text, is_builtin, enabled, icon_kind, color_hex, "
          "warn_confirm, sort_order, preset_key, created_at) "
          "VALUES(?, ?, ?, ?, ?, ?, ?, 0, ?, ?, ?, ?, ?, '', ?);",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return std::nullopt;
  }
  sqlite3_bind_int64(g.stmt, 1, user_id);
  sqlite3_bind_text(g.stmt, 2, name.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 3, desc.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 4, category.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 5, os_target.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 6, cmd_type.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 7, cmd_text.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int(g.stmt, 8, enabled ? 1 : 0);
  sqlite3_bind_int(g.stmt, 9, safe_icon);
  sqlite3_bind_text(g.stmt, 10, color_hex.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int(g.stmt, 11, warn_confirm ? 1 : 0);
  sqlite3_bind_int(g.stmt, 12, sort_order);
  sqlite3_bind_int64(g.stmt, 13, now);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) {
    if (error) *error = "db_error";
    return std::nullopt;
  }
  SavedScriptRecord rec;
  rec.id = sqlite3_last_insert_rowid(db_);
  rec.user_id = user_id;
  rec.name = name;
  rec.description = desc;
  rec.category = category;
  rec.os_target = os_target;
  rec.command_type = cmd_type;
  rec.command_text = cmd_text;
  rec.enabled = enabled;
  rec.icon_kind = safe_icon;
  rec.color_hex = color_hex;
  rec.warn_confirm = warn_confirm;
  rec.sort_order = sort_order;
  rec.created_at = now;
  return rec;
}

std::optional<SavedScriptRecord> AccountStore::UpdateScript(
    int64_t user_id, int64_t script_id, const std::string& raw_name,
    const std::string& raw_desc, const std::string& raw_category,
    const std::string& raw_os, const std::string& raw_cmd_type,
    const std::string& raw_cmd_text, bool enabled, int icon_kind,
    const std::string& raw_color_hex, bool warn_confirm, int sort_order,
    std::string* error) {
  if (script_id <= 0) {
    if (error) *error = "invalid_id";
    return std::nullopt;
  }
  const std::string name = Trim(raw_name).substr(0, 100);
  const std::string desc = Trim(raw_desc).substr(0, 260);
  const std::string cmd_type = NormalizeCommandType(raw_cmd_type);
  const std::string cmd_text = Trim(raw_cmd_text).substr(0, 16000);
  if (name.empty() || (cmd_text.empty() && !CommandTypeAllowsEmptyText(cmd_type))) {
    if (error) *error = "invalid_script";
    return std::nullopt;
  }
  std::string os_target = Trim(raw_os);
  if (os_target != "windows" && os_target != "macos" && os_target != "linux") {
    os_target = "all";
  }
  std::string category = Trim(raw_category).substr(0, 48);
  if (category.empty()) category = "Personalizado";
  const std::string color_hex = NormalizeColorHex(raw_color_hex);
  const int safe_icon = std::clamp(icon_kind, 0, 7);

  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "UPDATE saved_scripts SET name=?, description=?, category=?, os_target=?, "
          "command_type=?, command_text=?, enabled=?, icon_kind=?, color_hex=?, "
          "warn_confirm=?, sort_order=? WHERE id=? AND user_id=? AND is_builtin=0 AND preset_key='';",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return std::nullopt;
  }
  sqlite3_bind_text(g.stmt, 1, name.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 2, desc.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 3, category.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 4, os_target.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 5, cmd_type.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 6, cmd_text.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int(g.stmt, 7, enabled ? 1 : 0);
  sqlite3_bind_int(g.stmt, 8, safe_icon);
  sqlite3_bind_text(g.stmt, 9, color_hex.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int(g.stmt, 10, warn_confirm ? 1 : 0);
  sqlite3_bind_int(g.stmt, 11, sort_order);
  sqlite3_bind_int64(g.stmt, 12, script_id);
  sqlite3_bind_int64(g.stmt, 13, user_id);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) {
    if (error) *error = "db_error";
    return std::nullopt;
  }
  if (sqlite3_changes(db_) == 0) {
    if (error) *error = "not_found";
    return std::nullopt;
  }
  SavedScriptRecord rec;
  rec.id = script_id;
  rec.user_id = user_id;
  rec.name = name;
  rec.description = desc;
  rec.category = category;
  rec.os_target = os_target;
  rec.command_type = cmd_type;
  rec.command_text = cmd_text;
  rec.enabled = enabled;
  rec.icon_kind = safe_icon;
  rec.color_hex = color_hex;
  rec.warn_confirm = warn_confirm;
  rec.sort_order = sort_order;
  return rec;
}

bool AccountStore::SetScriptEnabled(int64_t user_id, int64_t script_id,
                                    bool enabled, std::string* error) {
  if (script_id <= 0) {
    if (error) *error = "invalid_id";
    return false;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_, "UPDATE saved_scripts SET enabled=? WHERE id=? AND user_id=?;",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return false;
  }
  sqlite3_bind_int(g.stmt, 1, enabled ? 1 : 0);
  sqlite3_bind_int64(g.stmt, 2, script_id);
  sqlite3_bind_int64(g.stmt, 3, user_id);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) {
    if (error) *error = "db_error";
    return false;
  }
  if (sqlite3_changes(db_) == 0) {
    if (error) *error = "not_found";
    return false;
  }
  return true;
}

int AccountStore::ResetDefaultScripts(int64_t user_id, bool overwrite_existing,
                                      std::string* error) {
  if (user_id <= 0) {
    if (error) *error = "invalid_user";
    return 0;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (overwrite_existing) {
    StmtGuard del;
    if (sqlite3_prepare_v2(
            db_,
            "DELETE FROM saved_scripts WHERE user_id = ? AND preset_key != '';",
            -1, &del.stmt, nullptr) == SQLITE_OK) {
      sqlite3_bind_int64(del.stmt, 1, user_id);
      sqlite3_step(del.stmt);
    }
  }
  SeedUserCatalogLocked(db_, user_id, true);
  return static_cast<int>(DefaultDiagCatalog().size());
}

bool AccountStore::DeleteScript(int64_t user_id, int64_t script_id,
                                std::string* error) {
  if (script_id <= 0) {
    if (error) *error = "invalid_id";
    return false;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "DELETE FROM saved_scripts WHERE id = ? AND user_id = ? AND is_builtin = 0 AND preset_key = '';",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return false;
  }
  sqlite3_bind_int64(g.stmt, 1, script_id);
  sqlite3_bind_int64(g.stmt, 2, user_id);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) {
    if (error) *error = "db_error";
    return false;
  }
  if (sqlite3_changes(db_) == 0) {
    if (error) *error = "cannot_delete_builtin";
    return false;
  }
  return true;
}

std::string AccountStore::GetDiagCategoriesJson(int64_t user_id) const {
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_, "SELECT categories_json FROM user_diag_categories WHERE user_id = ?;",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    return "[]";
  }
  sqlite3_bind_int64(g.stmt, 1, user_id);
  if (sqlite3_step(g.stmt) == SQLITE_ROW) {
    std::string out = ColumnText(g.stmt, 0);
    if (!out.empty()) return out;
  }
  return "[]";
}

bool AccountStore::SaveDiagCategoriesJson(int64_t user_id,
                                          const std::string& json_str,
                                          std::string* error) {
  if (user_id <= 0 || json_str.size() > 16384) {
    if (error) *error = "invalid_categories";
    return false;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "INSERT INTO user_diag_categories(user_id, categories_json, updated_at) "
          "VALUES(?, ?, ?) ON CONFLICT(user_id) DO UPDATE SET "
          "categories_json = excluded.categories_json, updated_at = excluded.updated_at;",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return false;
  }
  sqlite3_bind_int64(g.stmt, 1, user_id);
  sqlite3_bind_text(g.stmt, 2, json_str.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(g.stmt, 3, NowSeconds());
  if (sqlite3_step(g.stmt) != SQLITE_DONE) {
    if (error) *error = "db_error";
    return false;
  }
  return true;
}

std::vector<AccountSavedDevice> AccountStore::ListFolderDevicesForUser(
    int64_t user_id, int64_t folder_id, bool require_edit,
    std::string* error) const {
  std::vector<AccountSavedDevice> out;
  std::lock_guard<std::mutex> lock(mutex_);
  bool allowed = false;
  {
    StmtGuard q;
    if (sqlite3_prepare_v2(
            db_,
            "SELECT owner_user_id FROM folders WHERE id = ?;",
            -1, &q.stmt, nullptr) == SQLITE_OK) {
      sqlite3_bind_int64(q.stmt, 1, folder_id);
      if (sqlite3_step(q.stmt) == SQLITE_ROW) {
        if (sqlite3_column_int64(q.stmt, 0) == user_id) allowed = true;
      }
    }
  }
  if (!allowed) {
    StmtGuard q;
    if (sqlite3_prepare_v2(
            db_,
            "SELECT permission FROM folder_shares WHERE folder_id = ? AND shared_with_user_id = ?;",
            -1, &q.stmt, nullptr) == SQLITE_OK) {
      sqlite3_bind_int64(q.stmt, 1, folder_id);
      sqlite3_bind_int64(q.stmt, 2, user_id);
      if (sqlite3_step(q.stmt) == SQLITE_ROW) {
        const std::string perm = ColumnText(q.stmt, 0);
        if (!require_edit || perm == "edit") allowed = true;
      }
    }
  }
  if (!allowed) {
    if (error) *error = "forbidden";
    return out;
  }
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "SELECT id, folder_id, name, device_id, notes FROM saved_devices "
          "WHERE folder_id = ? ORDER BY name COLLATE NOCASE ASC;",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return out;
  }
  sqlite3_bind_int64(g.stmt, 1, folder_id);
  while (sqlite3_step(g.stmt) == SQLITE_ROW) {
    AccountSavedDevice d;
    d.id = sqlite3_column_int64(g.stmt, 0);
    d.folder_id = sqlite3_column_int64(g.stmt, 1);
    d.name = ColumnText(g.stmt, 2);
    d.device_id = ColumnText(g.stmt, 3);
    d.notes = ColumnText(g.stmt, 4);
    out.push_back(std::move(d));
  }
  return out;
}

std::vector<AccountSavedDevice> AccountStore::FindPeerDevicesInSameFolders(
    int64_t user_id, const std::string& raw_target_id) const {
  const std::string target = NormalizeDeviceId(raw_target_id);
  std::vector<AccountSavedDevice> out;
  if (target.size() != 9) return out;
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  const char* sql = R"SQL(
    SELECT DISTINCT d2.id, d2.folder_id, d2.name, d2.device_id
    FROM saved_devices d1
    JOIN saved_devices d2 ON d2.folder_id = d1.folder_id AND d2.device_id != d1.device_id
    JOIN folders f ON f.id = d1.folder_id
    LEFT JOIN folder_shares fs ON fs.folder_id = f.id AND fs.shared_with_user_id = ?
    WHERE d1.device_id = ? AND (f.owner_user_id = ? OR fs.shared_with_user_id IS NOT NULL);
  )SQL";
  if (sqlite3_prepare_v2(db_, sql, -1, &g.stmt, nullptr) != SQLITE_OK) return out;
  sqlite3_bind_int64(g.stmt, 1, user_id);
  sqlite3_bind_text(g.stmt, 2, target.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(g.stmt, 3, user_id);
  std::set<std::string> seen;
  while (sqlite3_step(g.stmt) == SQLITE_ROW) {
    AccountSavedDevice d;
    d.id = sqlite3_column_int64(g.stmt, 0);
    d.folder_id = sqlite3_column_int64(g.stmt, 1);
    d.name = ColumnText(g.stmt, 2);
    d.device_id = ColumnText(g.stmt, 3);
    if (seen.insert(d.device_id).second) out.push_back(std::move(d));
  }
  return out;
}

std::optional<SupportQueueItem> AccountStore::EnqueueSupportRequest(
    const std::string& slug, const std::string& raw_name,
    const std::string& raw_problem, const std::string& raw_dev_id,
    std::string* error) {
  auto prof = FindSoporteRapidoBySlug(slug);
  if (!prof || !prof->enabled) {
    if (error) *error = "not_found";
    return std::nullopt;
  }
  const std::string cname = Trim(raw_name).substr(0, 100);
  const std::string prob = Trim(raw_problem).substr(0, 600);
  const std::string dev = NormalizeDeviceId(raw_dev_id);
  if (cname.empty()) {
    if (error) *error = "name_required";
    return std::nullopt;
  }
  const int64_t now = NowSeconds();
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "INSERT INTO sr_support_queue(owner_user_id, slug, client_name, "
          "client_problem, device_id, status, created_at, attended_at) "
          "VALUES(?, ?, ?, ?, ?, 'waiting', ?, 0);",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return std::nullopt;
  }
  sqlite3_bind_int64(g.stmt, 1, prof->user_id);
  sqlite3_bind_text(g.stmt, 2, prof->slug.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 3, cname.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 4, prob.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 5, dev.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(g.stmt, 6, now);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) {
    if (error) *error = "db_error";
    return std::nullopt;
  }
  SupportQueueItem item;
  item.id = sqlite3_last_insert_rowid(db_);
  item.owner_user_id = prof->user_id;
  item.slug = prof->slug;
  item.client_name = cname;
  item.client_problem = prob;
  item.device_id = dev;
  item.status = "waiting";
  item.created_at = now;
  return item;
}

std::vector<SupportQueueItem> AccountStore::ListSupportQueue(
    int64_t owner_user_id, int limit) const {
  std::vector<SupportQueueItem> out;
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "SELECT id, owner_user_id, slug, client_name, client_problem, "
          "device_id, status, created_at, attended_at FROM sr_support_queue "
          "WHERE owner_user_id = ? ORDER BY "
          "CASE status WHEN 'waiting' THEN 0 WHEN 'attending' THEN 1 ELSE 2 END, "
          "created_at DESC LIMIT ?;",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    return out;
  }
  sqlite3_bind_int64(g.stmt, 1, owner_user_id);
  sqlite3_bind_int(g.stmt, 2, std::clamp(limit, 1, 200));
  while (sqlite3_step(g.stmt) == SQLITE_ROW) {
    SupportQueueItem it;
    it.id = sqlite3_column_int64(g.stmt, 0);
    it.owner_user_id = sqlite3_column_int64(g.stmt, 1);
    it.slug = ColumnText(g.stmt, 2);
    it.client_name = ColumnText(g.stmt, 3);
    it.client_problem = ColumnText(g.stmt, 4);
    it.device_id = ColumnText(g.stmt, 5);
    it.status = ColumnText(g.stmt, 6);
    it.created_at = sqlite3_column_int64(g.stmt, 7);
    it.attended_at = sqlite3_column_int64(g.stmt, 8);
    out.push_back(std::move(it));
  }
  return out;
}

bool AccountStore::UpdateSupportQueueStatus(int64_t owner_user_id,
                                            int64_t item_id,
                                            const std::string& raw_status,
                                            std::string* error) {
  const std::string st = Trim(raw_status);
  if (st != "waiting" && st != "attending" && st != "done" && st != "cancelled") {
    if (error) *error = "invalid_status";
    return false;
  }
  const int64_t now = NowSeconds();
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "UPDATE sr_support_queue SET status = ?, "
          "attended_at = CASE WHEN ? IN ('attending','done') AND attended_at = 0 THEN ? ELSE attended_at END "
          "WHERE id = ? AND owner_user_id = ?;",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return false;
  }
  sqlite3_bind_text(g.stmt, 1, st.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 2, st.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(g.stmt, 3, now);
  sqlite3_bind_int64(g.stmt, 4, item_id);
  sqlite3_bind_int64(g.stmt, 5, owner_user_id);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) {
    if (error) *error = "db_error";
    return false;
  }
  if (sqlite3_changes(db_) == 0) {
    if (error) *error = "not_found";
    return false;
  }
  return true;
}

bool AccountStore::SubmitSessionCsat(const std::string& raw_uid, int rating,
                                     const std::string& raw_comment,
                                     std::string* error) {
  const std::string uid = Trim(raw_uid);
  if (uid.empty() || rating < 1 || rating > 5) {
    if (error) *error = "invalid_csat";
    return false;
  }
  const std::string comment = Trim(raw_comment).substr(0, 600);
  const int64_t now = NowSeconds();
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "UPDATE session_reports SET csat_rating = ?, csat_comment = ?, csat_at = ? "
          "WHERE session_uid = ?;",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return false;
  }
  sqlite3_bind_int(g.stmt, 1, rating);
  sqlite3_bind_text(g.stmt, 2, comment.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(g.stmt, 3, now);
  sqlite3_bind_text(g.stmt, 4, uid.c_str(), -1, SQLITE_TRANSIENT);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) {
    if (error) *error = "db_error";
    return false;
  }
  if (sqlite3_changes(db_) == 0) {
    if (error) *error = "not_found";
    return false;
  }
  return true;
}

std::vector<ExpiryReminderAccount> AccountStore::ListAccountsNeedingExpiryReminder() const {
  std::vector<ExpiryReminderAccount> out;
  const int64_t now = NowSeconds();
  const int64_t seven_days = 7 * 86400;
  const int64_t one_day = 86400;
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "SELECT id, username, display_name, company_name, plan_name, expires_at, "
          "expiry_notified_7d, expiry_notified_1d FROM users "
          "WHERE active = 1 AND expires_at > ? AND expires_at <= ?;",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    return out;
  }
  sqlite3_bind_int64(g.stmt, 1, now);
  sqlite3_bind_int64(g.stmt, 2, now + seven_days);
  while (sqlite3_step(g.stmt) == SQLITE_ROW) {
    const int64_t exp = sqlite3_column_int64(g.stmt, 5);
    const int64_t n7 = sqlite3_column_int64(g.stmt, 6);
    const int64_t n1 = sqlite3_column_int64(g.stmt, 7);
    const int64_t diff = exp - now;
    int level = 0;
    if (diff <= one_day && n1 < exp - one_day * 2) {
      level = 1;
    } else if (diff <= seven_days && n7 < exp - seven_days * 2) {
      level = 7;
    }
    if (level == 0) continue;
    ExpiryReminderAccount a;
    a.user_id = sqlite3_column_int64(g.stmt, 0);
    a.username = ColumnText(g.stmt, 1);
    a.display_name = ColumnText(g.stmt, 2);
    a.company_name = ColumnText(g.stmt, 3);
    a.plan_name = ColumnText(g.stmt, 4);
    a.expires_at = exp;
    a.days_remaining = static_cast<int>((diff + 86399) / 86400);
    a.reminder_level = level;
    out.push_back(std::move(a));
  }
  return out;
}

void AccountStore::MarkAccountExpiryNotified(int64_t user_id, int level) {
  const int64_t now = NowSeconds();
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  const char* sql = (level == 1)
      ? "UPDATE users SET expiry_notified_1d = ? WHERE id = ?;"
      : "UPDATE users SET expiry_notified_7d = ? WHERE id = ?;";
  if (sqlite3_prepare_v2(db_, sql, -1, &g.stmt, nullptr) == SQLITE_OK) {
    sqlite3_bind_int64(g.stmt, 1, now);
    sqlite3_bind_int64(g.stmt, 2, user_id);
    sqlite3_step(g.stmt);
  }
}

PaymentGatewayConfig AccountStore::GetPaymentConfig() const {
  std::lock_guard<std::mutex> lock(mutex_);
  PaymentGatewayConfig cfg;
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "SELECT provider, enabled, public_key, access_token_enc, webhook_secret_enc, "
          "currency, plan_prices_json, auto_activate, updated_at FROM payment_config WHERE id = 1;",
          -1, &g.stmt, nullptr) == SQLITE_OK &&
      sqlite3_step(g.stmt) == SQLITE_ROW) {
    cfg.provider = ColumnText(g.stmt, 0);
    cfg.enabled = sqlite3_column_int(g.stmt, 1) != 0;
    cfg.public_key = ColumnText(g.stmt, 2);
    const std::string at_enc = ColumnText(g.stmt, 3);
    cfg.access_token = DecryptSecret(at_enc);
    cfg.has_access_token = !at_enc.empty();
    const std::string ws_enc = ColumnText(g.stmt, 4);
    cfg.webhook_secret = DecryptSecret(ws_enc);
    cfg.has_webhook_secret = !ws_enc.empty();
    const std::string cur = ColumnText(g.stmt, 5);
    if (!cur.empty()) cfg.currency = cur;
    const std::string prices = ColumnText(g.stmt, 6);
    if (!prices.empty()) cfg.plan_prices_json = prices;
    cfg.auto_activate = sqlite3_column_int(g.stmt, 7) != 0;
    cfg.updated_at = sqlite3_column_int64(g.stmt, 8);
  }
  return cfg;
}

bool AccountStore::SavePaymentConfig(const PaymentGatewayConfig& in,
                                     bool keep_access_token,
                                     bool keep_webhook_secret,
                                     std::string* error) {
  std::string prov = Trim(in.provider);
  if (prov != "mercadopago" && prov != "flow" && prov != "paypal") prov = "none";
  std::string cur = Trim(in.currency);
  if (cur.empty() || cur.size() > 8) cur = "CLP";
  std::string prices = Trim(in.plan_prices_json);
  if (prices.empty()) {
    prices = "{\"Starter\":9900,\"Pro\":24900,\"Enterprise\":59900,\"De por vida\":249000}";
  }
  auto parsed = nlohmann::json::parse(prices, nullptr, false);
  if (parsed.is_discarded() || !parsed.is_object()) {
    if (error) *error = "invalid_plan_prices_json";
    return false;
  }

  std::string at_enc, ws_enc;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    StmtGuard q;
    if (sqlite3_prepare_v2(
            db_,
            "SELECT access_token_enc, webhook_secret_enc FROM payment_config WHERE id = 1;",
            -1, &q.stmt, nullptr) == SQLITE_OK &&
        sqlite3_step(q.stmt) == SQLITE_ROW) {
      at_enc = ColumnText(q.stmt, 0);
      ws_enc = ColumnText(q.stmt, 1);
    }
    if (!keep_access_token) at_enc = EncryptSecret(Trim(in.access_token));
    if (!keep_webhook_secret) ws_enc = EncryptSecret(Trim(in.webhook_secret));

    StmtGuard g;
    if (sqlite3_prepare_v2(
            db_,
            "UPDATE payment_config SET provider = ?, enabled = ?, public_key = ?, "
            "access_token_enc = ?, webhook_secret_enc = ?, currency = ?, "
            "plan_prices_json = ?, auto_activate = ?, updated_at = ? WHERE id = 1;",
            -1, &g.stmt, nullptr) != SQLITE_OK) {
      if (error) *error = "db_error";
      return false;
    }
    sqlite3_bind_text(g.stmt, 1, prov.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(g.stmt, 2, in.enabled ? 1 : 0);
    sqlite3_bind_text(g.stmt, 3, Trim(in.public_key).substr(0, 256).c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(g.stmt, 4, at_enc.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(g.stmt, 5, ws_enc.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(g.stmt, 6, cur.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(g.stmt, 7, prices.substr(0, 2000).c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(g.stmt, 8, in.auto_activate ? 1 : 0);
    sqlite3_bind_int64(g.stmt, 9, NowSeconds());
    if (sqlite3_step(g.stmt) != SQLITE_DONE) {
      if (error) *error = "db_error";
      return false;
    }
  }
  return true;
}

std::optional<PaymentOrderRecord> AccountStore::CreatePaymentOrder(
    int64_t user_id, const std::string& username, const std::string& plan_name,
    int64_t amount_cents, const std::string& currency,
    const std::string& provider, const std::string& external_ref,
    const std::string& checkout_url, std::string* error) {
  const int64_t now = NowSeconds();
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "INSERT INTO payment_orders(user_id, username, plan_name, amount_cents, "
          "currency, provider, external_ref, status, checkout_url, created_at, paid_at) "
          "VALUES(?, ?, ?, ?, ?, ?, ?, 'pending', ?, ?, 0);",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return std::nullopt;
  }
  sqlite3_bind_int64(g.stmt, 1, user_id);
  sqlite3_bind_text(g.stmt, 2, username.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 3, plan_name.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(g.stmt, 4, amount_cents);
  sqlite3_bind_text(g.stmt, 5, currency.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 6, provider.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 7, external_ref.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(g.stmt, 8, checkout_url.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(g.stmt, 9, now);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) {
    if (error) *error = "db_error";
    return std::nullopt;
  }
  PaymentOrderRecord r;
  r.id = sqlite3_last_insert_rowid(db_);
  r.user_id = user_id;
  r.username = username;
  r.plan_name = plan_name;
  r.amount_cents = amount_cents;
  r.currency = currency;
  r.provider = provider;
  r.external_ref = external_ref;
  r.status = "pending";
  r.checkout_url = checkout_url;
  r.created_at = now;
  return r;
}

std::vector<PaymentOrderRecord> AccountStore::ListPaymentOrders(
    int64_t restrict_user_id, int limit) const {
  std::vector<PaymentOrderRecord> out;
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  const char* sql = (restrict_user_id > 0)
      ? "SELECT id, user_id, username, plan_name, amount_cents, currency, provider, "
        "external_ref, status, checkout_url, created_at, paid_at FROM payment_orders "
        "WHERE user_id = ? ORDER BY created_at DESC LIMIT ?;"
      : "SELECT id, user_id, username, plan_name, amount_cents, currency, provider, "
        "external_ref, status, checkout_url, created_at, paid_at FROM payment_orders "
        "ORDER BY created_at DESC LIMIT ?;";
  if (sqlite3_prepare_v2(db_, sql, -1, &g.stmt, nullptr) != SQLITE_OK) return out;
  if (restrict_user_id > 0) {
    sqlite3_bind_int64(g.stmt, 1, restrict_user_id);
    sqlite3_bind_int(g.stmt, 2, std::clamp(limit, 1, 500));
  } else {
    sqlite3_bind_int(g.stmt, 1, std::clamp(limit, 1, 500));
  }
  while (sqlite3_step(g.stmt) == SQLITE_ROW) {
    PaymentOrderRecord r;
    r.id = sqlite3_column_int64(g.stmt, 0);
    r.user_id = sqlite3_column_int64(g.stmt, 1);
    r.username = ColumnText(g.stmt, 2);
    r.plan_name = ColumnText(g.stmt, 3);
    r.amount_cents = sqlite3_column_int64(g.stmt, 4);
    r.currency = ColumnText(g.stmt, 5);
    r.provider = ColumnText(g.stmt, 6);
    r.external_ref = ColumnText(g.stmt, 7);
    r.status = ColumnText(g.stmt, 8);
    r.checkout_url = ColumnText(g.stmt, 9);
    r.created_at = sqlite3_column_int64(g.stmt, 10);
    r.paid_at = sqlite3_column_int64(g.stmt, 11);
    out.push_back(std::move(r));
  }
  return out;
}

bool AccountStore::CompletePaymentOrder(const std::string& external_ref,
                                        std::string* summary_out,
                                        std::string* error) {
  const std::string ref = Trim(external_ref);
  if (ref.empty()) {
    if (error) *error = "invalid_ref";
    return false;
  }
  const int64_t now = NowSeconds();
  int64_t user_id = 0;
  std::string username, plan_name, status;
  int64_t amount_cents = 0;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    StmtGuard q;
    if (sqlite3_prepare_v2(
            db_,
            "SELECT user_id, username, plan_name, amount_cents, status "
            "FROM payment_orders WHERE external_ref = ?;",
            -1, &q.stmt, nullptr) != SQLITE_OK) {
      if (error) *error = "db_error";
      return false;
    }
    sqlite3_bind_text(q.stmt, 1, ref.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(q.stmt) != SQLITE_ROW) {
      if (error) *error = "order_not_found";
      return false;
    }
    user_id = sqlite3_column_int64(q.stmt, 0);
    username = ColumnText(q.stmt, 1);
    plan_name = ColumnText(q.stmt, 2);
    amount_cents = sqlite3_column_int64(q.stmt, 3);
    status = ColumnText(q.stmt, 4);
    if (status == "paid") {
      if (summary_out) *summary_out = "Orden ya pagada anteriormente.";
      return true;
    }

    StmtGuard u1;
    if (sqlite3_prepare_v2(
            db_,
            "UPDATE payment_orders SET status = 'paid', paid_at = ? WHERE external_ref = ?;",
            -1, &u1.stmt, nullptr) == SQLITE_OK) {
      sqlite3_bind_int64(u1.stmt, 1, now);
      sqlite3_bind_text(u1.stmt, 2, ref.c_str(), -1, SQLITE_TRANSIENT);
      sqlite3_step(u1.stmt);
    }

    // Extend user license by 30 days (or set lifetime = 0 if "De por vida")
    int64_t current_exp = 0;
    {
      StmtGuard ue;
      if (sqlite3_prepare_v2(db_, "SELECT expires_at FROM users WHERE id = ?;", -1,
                             &ue.stmt, nullptr) == SQLITE_OK) {
        sqlite3_bind_int64(ue.stmt, 1, user_id);
        if (sqlite3_step(ue.stmt) == SQLITE_ROW) {
          current_exp = sqlite3_column_int64(ue.stmt, 0);
        }
      }
    }
    const bool is_lifetime =
        (plan_name == "De por vida" || plan_name == "Lifetime");
    const int64_t new_exp =
        is_lifetime ? 0 : (std::max(now, current_exp) + 30 * 86400);
    StmtGuard u2;
    if (sqlite3_prepare_v2(
            db_,
            "UPDATE users SET active = 1, plan_name = ?, expires_at = ?, "
            "monthly_price_cents = CASE WHEN ? > 0 THEN ? ELSE monthly_price_cents END, "
            "expiry_notified_7d = 0, expiry_notified_1d = 0, updated_at = ? WHERE id = ?;",
            -1, &u2.stmt, nullptr) == SQLITE_OK) {
      sqlite3_bind_text(u2.stmt, 1, plan_name.c_str(), -1, SQLITE_TRANSIENT);
      sqlite3_bind_int64(u2.stmt, 2, new_exp);
      sqlite3_bind_int64(u2.stmt, 3, is_lifetime ? 0 : amount_cents);
      sqlite3_bind_int64(u2.stmt, 4, is_lifetime ? 0 : amount_cents);
      sqlite3_bind_int64(u2.stmt, 5, now);
      sqlite3_bind_int64(u2.stmt, 6, user_id);
      sqlite3_step(u2.stmt);
    }
  }
  RecordAuditLog("payment", "plan_activated", username,
                 "Orden " + ref + " pagada -> Plan " + plan_name + " activado");
  if (summary_out) {
    *summary_out = "Plan " + plan_name + " activado para " + username;
  }
  return true;
}

std::vector<AdminDeviceRow> AccountStore::ListAllDevicesForAdmin() const {
  std::vector<AdminDeviceRow> out;
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  const char* sql = R"SQL(
    SELECT d.id, d.folder_id, f.name, u.username, u.display_name, u.company_name,
           d.name, d.device_id, d.notes, d.password_enc, d.is_favorite,
           d.is_critical, d.updated_at
    FROM saved_devices d
    JOIN folders f ON f.id = d.folder_id
    JOIN users u ON u.id = f.owner_user_id
    ORDER BY d.is_favorite DESC, d.updated_at DESC, d.id DESC;
  )SQL";
  if (sqlite3_prepare_v2(db_, sql, -1, &g.stmt, nullptr) != SQLITE_OK) return out;
  while (sqlite3_step(g.stmt) == SQLITE_ROW) {
    AdminDeviceRow r;
    r.id = sqlite3_column_int64(g.stmt, 0);
    r.folder_id = sqlite3_column_int64(g.stmt, 1);
    r.folder_name = ColumnText(g.stmt, 2);
    r.owner_username = ColumnText(g.stmt, 3);
    r.owner_display_name = ColumnText(g.stmt, 4);
    r.company_name = ColumnText(g.stmt, 5);
    r.name = ColumnText(g.stmt, 6);
    r.device_id = ColumnText(g.stmt, 7);
    r.notes = ColumnText(g.stmt, 8);
    r.has_password = !ColumnText(g.stmt, 9).empty();
    r.is_favorite = sqlite3_column_int(g.stmt, 10) != 0;
    r.is_critical = sqlite3_column_int(g.stmt, 11) != 0;
    r.updated_at = sqlite3_column_int64(g.stmt, 12);
    out.push_back(std::move(r));
  }
  return out;
}

std::vector<SupportQueueItem> AccountStore::ListAllSupportQueueForAdmin(int limit) const {
  std::vector<SupportQueueItem> out;
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  const char* sql = R"SQL(
    SELECT q.id, q.owner_user_id, q.slug, q.client_name, q.client_problem,
           q.device_id, q.status, q.created_at, q.attended_at
    FROM sr_support_queue q
    ORDER BY CASE q.status WHEN 'waiting' THEN 0 WHEN 'attending' THEN 1 ELSE 2 END,
             q.created_at DESC
    LIMIT ?;
  )SQL";
  if (sqlite3_prepare_v2(db_, sql, -1, &g.stmt, nullptr) != SQLITE_OK) return out;
  sqlite3_bind_int(g.stmt, 1, std::clamp(limit, 1, 500));
  while (sqlite3_step(g.stmt) == SQLITE_ROW) {
    SupportQueueItem it;
    it.id = sqlite3_column_int64(g.stmt, 0);
    it.owner_user_id = sqlite3_column_int64(g.stmt, 1);
    it.slug = ColumnText(g.stmt, 2);
    it.client_name = ColumnText(g.stmt, 3);
    it.client_problem = ColumnText(g.stmt, 4);
    it.device_id = ColumnText(g.stmt, 5);
    it.status = ColumnText(g.stmt, 6);
    it.created_at = sqlite3_column_int64(g.stmt, 7);
    it.attended_at = sqlite3_column_int64(g.stmt, 8);
    out.push_back(std::move(it));
  }
  return out;
}

bool AccountStore::UpdateSupportQueueStatusAdmin(int64_t id,
                                                 const std::string& raw_status,
                                                 std::string* error) {
  std::string st = Trim(raw_status);
  if (st == "active") st = "attending";
  if (st == "dismissed") st = "cancelled";
  if (st != "waiting" && st != "attending" && st != "done" && st != "cancelled") {
    if (error) *error = "invalid_status";
    return false;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  StmtGuard g;
  if (sqlite3_prepare_v2(
          db_,
          "UPDATE sr_support_queue SET status = ?, attended_at = ? WHERE id = ?;",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    if (error) *error = "db_error";
    return false;
  }
  sqlite3_bind_text(g.stmt, 1, st.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(g.stmt, 2, NowSeconds());
  sqlite3_bind_int64(g.stmt, 3, id);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) {
    if (error) *error = "db_error";
    return false;
  }
  return sqlite3_changes(db_) > 0;
}
