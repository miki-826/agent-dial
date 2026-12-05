' Starts the claude-watch bridge with no window. Log: bridge\bridge.log
Set sh = CreateObject("WScript.Shell")
sh.CurrentDirectory = "C:\Users\micke\src\claude-watch-console\bridge"
sh.Run "cmd /c """"C:\Program Files\nodejs\node.exe"" dist\index.js > bridge.log 2>&1""", 0, False
