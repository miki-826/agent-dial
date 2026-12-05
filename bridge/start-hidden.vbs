' Starts the agent-dial bridge with no window (log: bridge\bridge.log).
' Registered for Windows login by: node hooks/install.mjs --autostart
Set fso = CreateObject("Scripting.FileSystemObject")
Set sh = CreateObject("WScript.Shell")
sh.CurrentDirectory = fso.GetParentFolderName(WScript.ScriptFullName)
sh.Run "cmd /c node dist\index.js > bridge.log 2>&1", 0, False
