using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Net;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading;
using System.Web.Script.Serialization;
using System.Windows.Forms;
using Microsoft.Win32;

namespace Kontur.WindowsUpdate
{
    internal sealed class Release
    {
        public string tag_name { get; set; }
        public string body { get; set; }
        public bool draft { get; set; }
        public Asset[] assets { get; set; }
    }

    internal sealed class Asset
    {
        public string name { get; set; }
        public string digest { get; set; }
        public long size { get; set; }
    }

    internal class Update
    {
        public long Build;
        public string ExecutableHash;
        public string ArchiveHash;
        public long ArchiveSize;
    }

    internal sealed class Updater
    {
        internal const string Repository = "Hjgyhfyh/AyuGramDesktop";
        internal const string TagPrefix = "kontur-windows-";
        internal const string ArchiveName = "AyuGram-Kontur-Windows-x64.zip";
        internal const string ExecutableName = "AyuGram.exe";
        internal const string HashLabel = "AyuGram.exe SHA256 ";
        private const long MaximumArchiveSize = 512L * 1024 * 1024;
        private const long MaximumExecutableSize = 1024L * 1024 * 1024;
        private const string RunKey = @"Software\Microsoft\Windows\CurrentVersion\Run";
        private static readonly Regex HashPattern = new Regex(@"\A[0-9a-f]{64}\z", RegexOptions.IgnoreCase);

        private readonly string executable;
        private readonly string storage;
        private readonly string registration;
        private readonly string helper;

        internal Updater(string directory, string helperPath)
        {
            directory = Path.GetFullPath(directory);
            executable = Path.Combine(directory, ExecutableName);
            storage = Path.Combine(directory, ".kontur-updates");
            helper = helperPath;
            using (var sha = SHA256.Create())
            {
                var hash = ToHex(sha.ComputeHash(Encoding.UTF8.GetBytes(executable.ToUpperInvariant())));
                registration = "AyuGramKonturUpdates-" + hash.Substring(0, 20);
            }
        }

        private string InstalledState { get { return Path.Combine(storage, "installed.txt"); } }
        private string PendingState { get { return Path.Combine(storage, "pending.txt"); } }
        private string PendingExecutable { get { return Path.Combine(storage, "pending.exe"); } }

        [STAThread]
        private static void Main(string[] args)
        {
            var path = typeof(Updater).Assembly.Location;
            var updater = new Updater(Path.GetDirectoryName(path), path);
            if (args.Length == 1 && args[0] == "--watch")
            {
                updater.Watch();
                return;
            }

            Application.EnableVisualStyles();
            try
            {
                updater.Configure();
            }
            catch (Exception error)
            {
                MessageBox.Show(error.Message, "Обновления AyuGram «Контур»",
                    MessageBoxButtons.OK, MessageBoxIcon.Error);
            }
        }

        private void Configure()
        {
            const string title = "Обновления AyuGram «Контур»";
            EnsureRegularFile(executable);
            if (!File.Exists(executable))
                throw new InvalidOperationException("Положи KonturUpdate.exe рядом с тем AyuGram.exe, которым пользуешься, и запусти его.");

            using (var key = Registry.CurrentUser.CreateSubKey(RunKey))
            {
                if (key.GetValue(registration) != null)
                {
                    if (MessageBox.Show("Автообновления включены. Отключить их?", title,
                        MessageBoxButtons.YesNo, MessageBoxIcon.Question) == DialogResult.Yes)
                        key.DeleteValue(registration, false);
                    return;
                }
                var answer = MessageBox.Show(
                    "Включить автообновления этой копии AyuGram? Новые версии будут устанавливаться после выхода из приложения. Вход в Telegram сохранится.",
                    title, MessageBoxButtons.YesNo, MessageBoxIcon.Question);
                if (answer != DialogResult.Yes)
                    return;
                key.SetValue(registration, "\"" + helper + "\" --watch", RegistryValueKind.String);
            }
            try
            {
                Process.Start(new ProcessStartInfo(helper, "--watch") { UseShellExecute = false });
            }
            catch
            {
                using (var key = Registry.CurrentUser.OpenSubKey(RunKey, true))
                    if (key != null)
                        key.DeleteValue(registration, false);
                throw;
            }
        }

        private bool Enabled()
        {
            using (var key = Registry.CurrentUser.OpenSubKey(RunKey))
                return key != null && key.GetValue(registration) != null;
        }

        private void Watch()
        {
            using (var mutex = new Mutex(false, @"Local\" + registration))
            {
                try
                {
                    if (!mutex.WaitOne(0))
                        return;
                }
                catch (AbandonedMutexException) { }

                // Re-check the executable whenever the user signs into Windows.
                ServicePointManager.SecurityProtocol |= SecurityProtocolType.Tls12;
                var nextCheck = DateTime.MinValue;
                while (Enabled() && File.Exists(executable))
                {
                    try
                    {
                        PrepareStorage();
                        ApplyPending();
                        if (!File.Exists(PendingState) && DateTime.UtcNow >= nextCheck)
                        {
                            nextCheck = DateTime.UtcNow.AddMinutes(15);
                            CheckForUpdate();
                        }
                    }
                    catch (Exception error)
                    {
                        try
                        {
                            if (Directory.Exists(storage)
                                && (File.GetAttributes(storage) & FileAttributes.ReparsePoint) == 0)
                                File.WriteAllText(Path.Combine(storage, "last-error.txt"),
                                    DateTime.Now.ToString("s") + " " + error.Message);
                        }
                        catch (IOException) { }
                        catch (UnauthorizedAccessException) { }
                        nextCheck = DateTime.UtcNow.AddMinutes(15);
                    }
                    Thread.Sleep(TimeSpan.FromSeconds(15));
                }
            }
        }

        internal static Update NewestRelease(string json, long installed)
        {
            var releases = new JavaScriptSerializer().Deserialize<Release[]>(json);
            if (releases == null)
                return null;

            Update newest = null;
            foreach (var release in releases)
            {
                if (release == null || release.draft || release.tag_name == null
                    || !release.tag_name.StartsWith(TagPrefix, StringComparison.Ordinal))
                    continue;

                var raw = release.tag_name.Substring(TagPrefix.Length);
                long build;
                if (!TryBuild(raw, out build) || build <= installed
                    || (newest != null && build <= newest.Build))
                    continue;

                var assets = (release.assets ?? new Asset[0])
                    .Where(a => a != null && a.name == ArchiveName).ToArray();
                var marker = Regex.Match(release.body ?? "", "(?m)^"
                    + Regex.Escape(HashLabel) + "([0-9a-fA-F]{64})[ \t]*\r?$");
                if (assets.Length != 1 || !marker.Success)
                    continue;

                var asset = assets[0];
                if (asset.digest == null || !asset.digest.StartsWith("sha256:", StringComparison.Ordinal)
                    || !HashPattern.IsMatch(asset.digest.Substring(7))
                    || asset.size <= 0 || asset.size > MaximumArchiveSize)
                    continue;

                newest = new Update
                {
                    Build = build,
                    ExecutableHash = marker.Groups[1].Value,
                    ArchiveHash = asset.digest.Substring(7),
                    ArchiveSize = asset.size,
                };
            }
            return newest;
        }

        private void CheckForUpdate()
        {
            var installed = ReadBuild(InstalledState);
            using (var client = new WebClient())
            {
                client.Headers[HttpRequestHeader.UserAgent] = "Kontur-AyuGram-Windows-Updater";
                client.Headers[HttpRequestHeader.Accept] = "application/vnd.github+json";
                var json = client.DownloadString("https://api.github.com/repos/"
                    + Repository + "/releases?per_page=30");
                var release = NewestRelease(json, installed);
                if (release == null)
                    return;

                if (EqualHash(HashFile(executable), release.ExecutableHash))
                {
                    WriteTextAtomically(InstalledState, release.Build.ToString(CultureInfo.InvariantCulture));
                    return;
                }

                var zip = Path.Combine(storage, "download.zip");
                EnsureRegularFile(zip);
                client.Headers[HttpRequestHeader.Accept] = "application/octet-stream";
                try
                {
                    client.DownloadFile("https://github.com/" + Repository + "/releases/download/"
                        + TagPrefix + release.Build.ToString(CultureInfo.InvariantCulture)
                        + "/" + ArchiveName, zip);
                    Stage(zip, release);
                }
                finally
                {
                    File.Delete(zip);
                }
            }
            if (Enabled())
                ApplyPending();
        }

        internal void Stage(string zip, Update release)
        {
            PrepareStorage();
            if (new FileInfo(zip).Length != release.ArchiveSize
                || !EqualHash(HashFile(zip), release.ArchiveHash))
                throw new InvalidDataException("Проверка ZIP не прошла.");

            var temporary = PendingExecutable + ".tmp";
            EnsureRegularFile(temporary);
            EnsureRegularFile(PendingExecutable);
            try
            {
                using (var archive = ZipFile.OpenRead(zip))
                {
                    if (archive.Entries.Count != 1 || archive.Entries[0].FullName != ExecutableName
                        || archive.Entries[0].Length <= 0 || archive.Entries[0].Length > MaximumExecutableSize)
                        throw new InvalidDataException("Неожиданное содержимое обновления.");

                    using (var input = archive.Entries[0].Open())
                    using (var output = new FileStream(temporary, FileMode.Create, FileAccess.Write, FileShare.None))
                    {
                        input.CopyTo(output);
                        output.Flush(true);
                    }
                }
                if (!EqualHash(HashFile(temporary), release.ExecutableHash))
                    throw new InvalidDataException("Проверка AyuGram.exe не прошла.");

                File.Delete(PendingExecutable);
                File.Move(temporary, PendingExecutable);
                WriteTextAtomically(PendingState, release.Build.ToString(CultureInfo.InvariantCulture)
                    + "\n" + release.ExecutableHash);
            }
            finally
            {
                File.Delete(temporary);
            }
        }

        internal bool ApplyPending()
        {
            EnsureRegularFile(PendingState);
            if (!File.Exists(PendingState))
                return false;

            var state = File.ReadAllLines(PendingState);
            long build;
            if (state.Length != 2 || !TryBuild(state[0], out build)
                || !HashPattern.IsMatch(state[1]))
                throw new InvalidDataException("Некорректная запись о готовом обновлении.");

            EnsureRegularFile(PendingExecutable);
            EnsureRegularFile(executable);
            if (build > ReadBuild(InstalledState))
            {
                if (File.Exists(PendingExecutable))
                {
                    if (IsRunning())
                        return false;
                    if (!EqualHash(HashFile(PendingExecutable), state[1]))
                        throw new InvalidDataException("Контрольная сумма готового обновления изменилась.");

                    var backup = Path.Combine(storage, "previous.exe");
                    EnsureRegularFile(backup);
                    // The Windows image lock also protects a launch during the swap.
                    File.Replace(PendingExecutable, executable, backup, true);
                }
                else if (!EqualHash(HashFile(executable), state[1]))
                {
                    File.Delete(PendingState);
                    return false;
                }
                WriteTextAtomically(InstalledState, build.ToString(CultureInfo.InvariantCulture));
            }
            File.Delete(PendingExecutable);
            File.Delete(PendingState);
            return true;
        }

        private bool IsRunning()
        {
            var running = false;
            foreach (var process in Process.GetProcessesByName("AyuGram"))
            {
                using (process)
                {
                    try
                    {
                        running |= string.Equals(process.MainModule.FileName, executable,
                            StringComparison.OrdinalIgnoreCase);
                    }
                    catch (InvalidOperationException) { }
                    catch (System.ComponentModel.Win32Exception) { }
                }
            }
            return running;
        }

        private void PrepareStorage()
        {
            Directory.CreateDirectory(storage);
            if ((File.GetAttributes(storage) & FileAttributes.ReparsePoint) != 0)
                throw new IOException("Папка обновлений должна находиться рядом с AyuGram.exe.");
        }

        private static void EnsureRegularFile(string path)
        {
            if (File.Exists(path) && (File.GetAttributes(path) & FileAttributes.ReparsePoint) != 0)
                throw new IOException("Символическая ссылка вместо файла обновления.");
        }

        private static bool TryBuild(string raw, out long build)
        {
            return long.TryParse(raw, NumberStyles.None, CultureInfo.InvariantCulture, out build)
                && build > 0 && build.ToString(CultureInfo.InvariantCulture) == raw;
        }

        private static long ReadBuild(string path)
        {
            EnsureRegularFile(path);
            long build;
            return File.Exists(path) && TryBuild(File.ReadAllText(path), out build) ? build : 0;
        }

        private static void WriteTextAtomically(string path, string value)
        {
            var temporary = path + ".tmp";
            EnsureRegularFile(path);
            EnsureRegularFile(temporary);
            File.WriteAllText(temporary, value);
            if (File.Exists(path))
                File.Replace(temporary, path, null);
            else
                File.Move(temporary, path);
        }

        internal static string HashFile(string path)
        {
            using (var sha = SHA256.Create())
            using (var stream = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read))
                return ToHex(sha.ComputeHash(stream));
        }

        private static string ToHex(byte[] bytes)
        {
            return BitConverter.ToString(bytes).Replace("-", "").ToLowerInvariant();
        }

        private static bool EqualHash(string first, string second)
        {
            return string.Equals(first, second, StringComparison.OrdinalIgnoreCase);
        }
    }
}
