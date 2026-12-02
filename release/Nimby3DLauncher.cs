// Nimby3D.exe: starts the Nimby3D manager (runtime\pythonw.exe manager\app.py) from its own folder, with no
// console window. Built with the .NET Framework C# compiler, targeting Windows x64.
//
//   Nimby3D.exe [arguments for manager\app.py]
//   Nimby3D.exe --launcher-report <file>   only check the package and write what was found to <file> (JSON)
//
// Before Python starts, the Mark of the Web (the Zone.Identifier stream every file extracted from a downloaded
// ZIP carries) is taken off the package's own files, as Windows' "Unblock" does: .NET refuses to load
// assemblies that carry it, and the window of the manager is drawn through .NET.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.RegularExpressions;
using System.Windows.Forms;

internal static class Nimby3DLauncher
{
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern bool DeleteFileW(string path);

    private sealed class LaunchProblem : Exception
    {
        public LaunchProblem(string message) : base(message) { }
    }

    private const string Title = "Nimby3D";

    private static readonly string ZipMessage =
        "Nimby3D is being run from inside the ZIP file.\n\n" +
        "Please extract everything first: right-click the ZIP file, choose \"Extract All...\", " +
        "then open the extracted folder and double-click Nimby3D.exe.\n\n" +
        "Nimby3D 正在压缩包里运行。\n\n" +
        "请先完整解压：右键点击 ZIP 文件，选择“全部解压缩...”，然后打开解压出来的文件夹，双击 Nimby3D.exe。";

    private static string IncompleteMessage(IEnumerable<string> missing)
    {
        string list = string.Join(", ", missing);
        return "Some files of Nimby3D are missing: " + list + "\n\n" +
               "Please download the ZIP again from the Releases page and extract everything into a new folder.\n\n" +
               "Nimby3D 的部分文件缺失：" + list + "\n\n" +
               "请重新从 Releases 页面下载 ZIP，并完整解压到一个新文件夹。";
    }

    // Windows Explorer runs an .exe from inside a ZIP by copying it alone to %TEMP%\Temp1_<name>.zip\...;
    // 7-Zip and WinRAR use %TEMP%\7zO... and %TEMP%\Rar$EX...
    private static bool LooksLikeInsideZip(string folder)
    {
        if (Regex.IsMatch(folder, @"\\Temp\d*_[^\\]+\.zip(\\|$)", RegexOptions.IgnoreCase)) return true;
        string temp = Path.GetTempPath().TrimEnd('\\');
        return folder.StartsWith(temp, StringComparison.OrdinalIgnoreCase) &&
               Regex.IsMatch(folder, @"\\(7zO[^\\]*|Rar\$EX[^\\]*)(\\|$)", RegexOptions.IgnoreCase);
    }

    private static int Unblock(string root)
    {
        int count = 0;
        foreach (string file in Directory.EnumerateFiles(root, "*", SearchOption.AllDirectories))
        {
            if (DeleteFileW(file + ":Zone.Identifier")) count++;
        }
        return count;
    }

    private static string Quote(string value)
    {
        if (value.Length > 0 && value.IndexOfAny(new[] { ' ', '\t', '"' }) < 0) return value;
        return "\"" + value.Replace("\"", "\\\"").TrimEnd('\\') + "\"";
    }

    private static string Json(string value)
    {
        var sb = new StringBuilder("\"");
        foreach (char c in value ?? "")
        {
            if (c == '"' || c == '\\') sb.Append('\\').Append(c);
            else if (c < ' ') sb.AppendFormat("\\u{0:x4}", (int)c);
            else sb.Append(c);
        }
        return sb.Append('"').ToString();
    }

    [STAThread]
    private static int Main(string[] args)
    {
        string report = null;
        var forward = new List<string>();
        for (int i = 0; i < args.Length; i++)
        {
            if (args[i] == "--launcher-report" && i + 1 < args.Length) report = Path.GetFullPath(args[++i]);
            else forward.Add(args[i]);
        }
        string app = AppDomain.CurrentDomain.BaseDirectory.TrimEnd('\\');
        try
        {
            if (!Environment.Is64BitOperatingSystem)
                throw new LaunchProblem("Nimby3D needs 64-bit Windows 10 or 11.\n\nNimby3D 需要 64 位的 Windows 10 或 11。");
            string pythonw = Path.Combine(app, "runtime", "pythonw.exe");
            string main = Path.Combine(app, "manager", "app.py");
            var missing = new List<string>();
            if (!File.Exists(pythonw)) missing.Add(@"runtime\pythonw.exe");
            if (!File.Exists(main)) missing.Add(@"manager\app.py");
            if (!File.Exists(Path.Combine(app, "tools", "install.py"))) missing.Add(@"tools\install.py");
            if (!File.Exists(Path.Combine(app, "manager", "payload", "nimby3d.addon64"))) missing.Add(@"manager\payload\nimby3d.addon64");
            if (missing.Count > 0)
                throw new LaunchProblem(LooksLikeInsideZip(app) ? ZipMessage : IncompleteMessage(missing));
            int unblocked = Unblock(app);
            if (report != null)
            {
                File.WriteAllText(report, "{\"ok\": true, \"folder\": " + Json(app) + ", \"python\": " + Json(pythonw) +
                                          ", \"unblocked\": " + unblocked + "}", new UTF8Encoding(false));
                return 0;
            }
            var arguments = new StringBuilder(Quote(main));
            foreach (string a in forward) arguments.Append(' ').Append(Quote(a));
            var start = new ProcessStartInfo(pythonw, arguments.ToString())
            {
                WorkingDirectory = app,
                UseShellExecute = false,
                CreateNoWindow = true,
            };
            start.EnvironmentVariables.Remove("PYTHONHOME");
            start.EnvironmentVariables.Remove("PYTHONPATH");
            Process.Start(start).Dispose();
            return 0;
        }
        catch (Exception error)
        {
            string message = error is LaunchProblem ? error.Message
                : "Nimby3D could not start / Nimby3D 无法启动：\n\n" + error.Message;
            if (report != null)
            {
                File.WriteAllText(report, "{\"ok\": false, \"folder\": " + Json(app) + ", \"message\": " + Json(message) + "}",
                                  new UTF8Encoding(false));
                return 1;
            }
            MessageBox.Show(message, Title, MessageBoxButtons.OK, MessageBoxIcon.Warning);
            return 1;
        }
    }
}
