using System;
using System.IO;
using System.IO.Compression;
using System.Web.Script.Serialization;

namespace Kontur.WindowsUpdate
{
    internal static class UpdaterTests
    {
        private static void Main()
        {
            var root = Path.Combine(Path.GetTempPath(), "kontur-update-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(root);
            try
            {
                var app = Path.Combine(root, Updater.ExecutableName);
                var tdata = Path.Combine(root, "tdata");
                Directory.CreateDirectory(tdata);
                var session = Path.Combine(tdata, "key_datas");
                File.WriteAllText(app, "old app");
                File.WriteAllText(session, "existing session");
                var originalSession = Updater.HashFile(session);

                var updater = new Updater(root, Path.Combine(root, "KonturUpdate.exe"));
                var first = Package(root, 10, "new app", Updater.ExecutableName);
                var latest = Updater.NewestRelease(new JavaScriptSerializer().Serialize(new[]
                {
                    ReleaseFor(first),
                    new Release { tag_name = "v8.0.0" },
                    new Release { tag_name = Updater.TagPrefix + "11", draft = true },
                    new Release { tag_name = Updater.TagPrefix + "12", body = "missing digest" },
                }), 9);
                Check(latest != null && latest.Build == 10, "Only the Kontur channel is selected.");
                Check(Updater.NewestRelease(new JavaScriptSerializer().Serialize(new[]
                    { ReleaseFor(first) }), 10) == null, "Installed builds do not download again.");

                ExpectBadArchive(() => updater.Stage(first.Zip, new Update
                {
                    Build = first.Build,
                    ArchiveSize = first.ArchiveSize,
                    ArchiveHash = new string('0', 64),
                    ExecutableHash = first.ExecutableHash,
                }));
                var traversal = Package(root, 11, "other file", "../AyuGram.exe");
                ExpectBadArchive(() => updater.Stage(traversal.Zip, traversal));
                Check(File.ReadAllText(app) == "old app", "The installed app survives an invalid ZIP.");

                updater.Stage(first.Zip, first);
                Check(File.ReadAllText(app) == "old app", "Staging preserves the installed executable.");
                using (new FileStream(app, FileMode.Open, FileAccess.Read, FileShare.Read))
                {
                    try { updater.ApplyPending(); }
                    catch (IOException) { }
                    Check(File.ReadAllText(app) == "old app", "A locked executable stays in place.");
                }
                Check(updater.ApplyPending(), "Pending update applies once the executable is unlocked.");
                Check(File.ReadAllText(app) == "new app", "The executable is replaced in the same folder.");
                var backup = Path.Combine(root, ".kontur-updates", "previous.exe");
                Check(File.ReadAllText(backup) == "old app", "The previous build remains available.");

                var second = Package(root, 13, "second update", Updater.ExecutableName);
                updater.Stage(second.Zip, second);
                Check(updater.ApplyPending(), "A second update replaces the previous rollback copy.");
                Check(File.ReadAllText(app) == "second update", "The second executable is installed.");
                Check(File.ReadAllText(backup) == "new app", "Only the previous executable is retained.");
                Check(!updater.ApplyPending(), "A completed update does not repeat.");
                Check(originalSession == Updater.HashFile(session), "The existing Telegram session did not change.");
                Console.WriteLine("Windows update checks passed.");
            }
            finally
            {
                Directory.Delete(root, true);
            }
        }

        private sealed class Fixture : Update
        {
            public string Zip;
        }

        private static Fixture Package(string root, long build, string version, string entryName)
        {
            var executable = Path.Combine(root, "fixture.exe");
            var zip = Path.Combine(root, build + ".zip");
            File.WriteAllText(executable, version);
            using (var archive = ZipFile.Open(zip, ZipArchiveMode.Create))
                archive.CreateEntryFromFile(executable, entryName);
            return new Fixture
            {
                Build = build,
                Zip = zip,
                ArchiveSize = new FileInfo(zip).Length,
                ArchiveHash = Updater.HashFile(zip),
                ExecutableHash = Updater.HashFile(executable),
            };
        }

        private static Release ReleaseFor(Update release)
        {
            return new Release
            {
                tag_name = Updater.TagPrefix + release.Build,
                body = Updater.HashLabel + release.ExecutableHash,
                assets = new[] { new Asset
                {
                    name = Updater.ArchiveName,
                    digest = "sha256:" + release.ArchiveHash,
                    size = release.ArchiveSize,
                } },
            };
        }

        private static void ExpectBadArchive(Action action)
        {
            try { action(); }
            catch (InvalidDataException) { return; }
            throw new Exception("Invalid update was accepted.");
        }

        private static void Check(bool success, string message)
        {
            if (!success)
                throw new Exception(message);
        }
    }
}
