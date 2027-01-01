// The programs Octa can run in: every Cinema 4D and every KOMPAS-3D of this computer.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Text;
using System.Text.RegularExpressions;
using System.Xml;
using Microsoft.Win32;
using IOPath = System.IO.Path;

namespace Octa
{

abstract class Target
{
	public string Id, Name, Note;           // Note: why it cannot be used, or what to know
	public bool Usable = true, Recommended = true;

	public abstract bool Connected { get; }
	// folder: where Octa is installed.
	public abstract void Connect(string folder);
	public abstract void Disconnect();
	public abstract bool Running { get; }
	// What to start it with, or null.
	public abstract string Program { get; }
	public abstract string Hint { get; }

	public static List<Target> All()
	{
		var programs = CinemaTarget.Find().Concat(KompasTarget.Find()).ToList();
		// A computer without any of them can still help the others.
		programs.Add(new NetworkTarget { Recommended = !programs.Any(t => t.Usable) });
		return programs;
	}
}

// The program that lets computers render together. Being connected means that it starts with Windows or is in the start menu.
class NetworkTarget : Target
{
	const string Run = @"Software\Microsoft\Windows\CurrentVersion\Run", RunName = "Octa Network", File2 = "OctaNetwork.exe";

	public NetworkTarget()
	{
		Id = "network";
		Name = "Octa Network";
		Note = "render together with your other computers";
	}

	static string Shortcut { get { return IOPath.Combine(Environment.GetFolderPath(Environment.SpecialFolder.Programs), "Octa Network.lnk"); } }
	public static string Data { get { return IOPath.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Octa", "network"); } }

	public override bool Connected { get { return File.Exists(Shortcut); } }

	public override void Connect(string folder)
	{
		var program = IOPath.Combine(folder, File2);
		var type = Type.GetTypeFromProgID("WScript.Shell");
		var shell = Activator.CreateInstance(type);
		var link = type.InvokeMember("CreateShortcut", BindingFlags.InvokeMethod, null, shell, new object[] { Shortcut });
		link.GetType().InvokeMember("TargetPath", BindingFlags.SetProperty, null, link, new object[] { program });
		link.GetType().InvokeMember("WorkingDirectory", BindingFlags.SetProperty, null, link, new object[] { folder });
		link.GetType().InvokeMember("Save", BindingFlags.InvokeMethod, null, link, null);
		using (var key = Registry.CurrentUser.CreateSubKey(Run))
			key.SetValue(RunName, "\"" + program + "\" /tray");
	}

	public override void Disconnect()
	{
		File.Delete(Shortcut);
		using (var key = Registry.CurrentUser.CreateSubKey(Run))
			key.DeleteValue(RunName, false);
	}

	// Asks it to end and waits, because its files are about to be replaced.
	public static void Stop(string folder)
	{
		var program = IOPath.Combine(folder, File2);
		if (!File.Exists(program))
			return;
		using (var asked = Process.Start(new ProcessStartInfo(program, "/quit") { UseShellExecute = false }))
			asked.WaitForExit(15000);
		// Their files are free only when they are really gone.
		foreach (var name in new[] { "OctaNetwork", "octa_worker" })
			foreach (var process in Process.GetProcessesByName(name))
				using (process)
					try
					{
						if (process.MainModule.FileName.StartsWith(folder.TrimEnd('\\') + "\\", StringComparison.OrdinalIgnoreCase))
							process.WaitForExit(10000);
					}
					catch (System.ComponentModel.Win32Exception) { }        // of another user
					catch (InvalidOperationException) { }       // gone meanwhile
	}

	public static void Start(string folder)
	{
		Process.Start(new ProcessStartInfo(IOPath.Combine(folder, File2), "/tray") { UseShellExecute = false, WorkingDirectory = folder }).Dispose();
	}

	public override bool Running { get { return false; } }       // it is closed without asking
	public override string Program { get { return Connected ? Shortcut : null; } }
	public override string Hint { get { return "Octa Network: it runs next to the clock. Start it on every computer and connect them with a code."; } }
}

// Cinema 4D finds the plugin in its preferences: 2024 through a link, 2025 in a folder with its own build of the plugin,
// where everything that both share is a link or a copy.
class CinemaTarget : Target
{
	const string Link = "Octa", Mark = "octa.shared", Plugin = "spektra.xdl64";
	// The file with the plugin for a version, as it is called where Octa is installed.
	static readonly Dictionary<string, string> Builds = new Dictionary<string, string> { { "2024", Plugin }, { "2025", "spektra.2025" } };
	static readonly string[] Shared = { "res", "library", "help", "user" }, Copied = { "spektra_engine.dll", "slang-compiler.dll", "LICENSE" };
	public static string Root = IOPath.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData), "Maxon");

	string preferences, version;

	// One folder of preferences for every installation. Those with another suffix belong to other tools of it.
	public static IEnumerable<Target> Find()
	{
		if (!Directory.Exists(Root))
			return new Target[0];
		var found = new List<CinemaTarget>();
		foreach (var folder in Directory.GetDirectories(Root))
		{
			var match = Regex.Match(IOPath.GetFileName(folder), @"^(?:Maxon )?Cinema 4D (?:R)?(\d+)_([0-9A-Fa-f]{8})$");
			if (!match.Success)
				continue;
			var target = new CinemaTarget { preferences = folder, version = match.Groups[1].Value, Id = "cinema:" + IOPath.GetFileName(folder), Name = "Cinema 4D " + match.Groups[1].Value };
			if (!Builds.ContainsKey(target.version))
			{
				target.Usable = target.Recommended = false;
				target.Note = "needs Cinema 4D " + string.Join(" or ", Builds.Keys);
			}
			found.Add(target);
		}
		// Preferences stay behind when Cinema 4D is removed or moved. What belongs to which cannot be told, so as many are
		// recommended as there are programs of that version, those used last first. The others can still be chosen.
		foreach (var group in found.Where(t => t.Usable).GroupBy(t => t.version))
			foreach (var target in group.OrderByDescending(t => t.LastUsed).Skip(Programs(group.Key).Count))
			{
				target.Recommended = false;
				target.Note = "program not found";
			}
		// Two installations of one version differ only in the suffix Cinema 4D gives them.
		foreach (var group in found.GroupBy(t => t.version).Where(g => g.Count() > 1))
			foreach (var target in group)
				target.Name += " (" + target.Id.Substring(target.Id.Length - 8) + ")";
		return found.OrderByDescending(t => t.Usable).ThenByDescending(t => t.Recommended).ThenByDescending(t => t.version);
	}

	string Path { get { return IOPath.Combine(preferences, "plugins", Link); } }

	static bool IsLink(string path)
	{
		return Directory.Exists(path) && (File.GetAttributes(path) & FileAttributes.ReparsePoint) != 0;
	}

	bool IsOwnFolder { get { return !IsLink(Path) && File.Exists(IOPath.Combine(Path, Mark)); } }

	public override bool Connected { get { return IsLink(Path) || IsOwnFolder; } }

	public override void Connect(string folder)
	{
		Directory.CreateDirectory(IOPath.GetDirectoryName(Path));
		if (Directory.Exists(Path) || File.Exists(Path))
			throw new IOException("There is already something else at " + Path);
		if (Builds[version] == Plugin)
		{
			MakeLink(Path, folder);
			return;
		}
		Directory.CreateDirectory(Path);
		File.WriteAllText(IOPath.Combine(Path, Mark), folder);
		foreach (var name in Shared)
			MakeLink(IOPath.Combine(Path, name), IOPath.Combine(folder, name));
		foreach (var name in Copied)
			File.Copy(IOPath.Combine(folder, name), IOPath.Combine(Path, name));
		File.Copy(IOPath.Combine(folder, Builds[version]), IOPath.Combine(Path, Plugin));
	}

	void MakeLink(string link, string to)
	{
		var info = new ProcessStartInfo("cmd.exe", "/d /c mklink /J \"" + link + "\" \"" + to + "\"") { CreateNoWindow = true, UseShellExecute = false };
		using (var process = Process.Start(info))
		{
			process.WaitForExit();
			if (process.ExitCode != 0 || !IsLink(link))
				throw new IOException(Name + " could not be connected: " + link);
		}
	}

	public override void Disconnect()
	{
		// Only links go, never what they lead to.
		if (IsLink(Path))
			Directory.Delete(Path, false);
		else if (IsOwnFolder)
		{
			foreach (var name in Shared.Select(n => IOPath.Combine(Path, n)).Where(IsLink))
				Directory.Delete(name, false);
			foreach (var name in Copied.Concat(new[] { Plugin, Mark }))
				File.Delete(IOPath.Combine(Path, name));
			if (!Directory.EnumerateFileSystemEntries(Path).Any())
				Directory.Delete(Path, false);
		}
	}

	public override bool Running { get { return Process.GetProcessesByName("Cinema 4D").Length > 0; } }

	DateTime LastUsed
	{
		get
		{
			try
			{
				return new DirectoryInfo(IOPath.Combine(preferences, "prefs")).GetFiles().Select(f => f.LastWriteTimeUtc).DefaultIfEmpty(DateTime.MinValue).Max();
			}
			catch (IOException)
			{
				return DateTime.MinValue;
			}
			catch (UnauthorizedAccessException)
			{
				return DateTime.MinValue;
			}
		}
	}

	// Every installed Cinema 4D of a version: from the list of installed programs and in the usual places.
	static List<string> Programs(string version)
	{
		var folders = new List<string>();
		foreach (var root in new[] { RegistryHive.LocalMachine, RegistryHive.CurrentUser })
			foreach (var view in new[] { RegistryView.Registry64, RegistryView.Registry32 })
				using (var hive = RegistryKey.OpenBaseKey(root, view))
				using (var list = hive.OpenSubKey(@"SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall"))
					foreach (var name in list == null ? new string[0] : list.GetSubKeyNames())
						using (var entry = list.OpenSubKey(name))
						{
							var title = entry == null ? null : entry.GetValue("DisplayName") as string;
							var place = entry == null ? null : entry.GetValue("InstallLocation") as string;
							if (title != null && !string.IsNullOrWhiteSpace(place) && Regex.IsMatch(title, @"Cinema 4D (?:R)?" + version + @"\b"))
								folders.Add(place.Trim().Trim('"'));
						}
		foreach (var drive in DriveInfo.GetDrives().Where(d => d.DriveType == DriveType.Fixed && d.IsReady))
			foreach (var folder in new[] { "", "Program Files", IOPath.Combine("Program Files", "Maxon") })
				folders.Add(IOPath.Combine(drive.RootDirectory.FullName, folder, "Maxon Cinema 4D " + version));
		var programs = new List<string>();
		foreach (var folder in folders)
			try
			{
				var program = IOPath.GetFullPath(IOPath.Combine(folder, "Cinema 4D.exe"));
				if (File.Exists(program) && !programs.Contains(program, StringComparer.OrdinalIgnoreCase))
					programs.Add(program);
			}
			catch (ArgumentException)
			{
				// Nonsense in the list of installed programs.
			}
			catch (NotSupportedException)
			{
			}
		return programs;
	}

	public override string Program { get { return Programs(version).FirstOrDefault(); } }

	public override string Hint { get { return "Cinema 4D: choose Octa in Render Settings, or open Octa, Live Viewer in the main menu."; } }
}

// KOMPAS-3D keeps a list of applications for every version and user.
class KompasTarget : Target
{
	const string Library = "octa.rtw";
	// The version this library was made with, and the oldest that may work.
	const int Made = 24, Oldest = 22;
	public static string Root = IOPath.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData), "ASCON", "KOMPAS-3D");

	string program, list;

	public static IEnumerable<Target> Find()
	{
		var found = new List<KompasTarget>();
		using (var machine = RegistryKey.OpenBaseKey(RegistryHive.LocalMachine, RegistryView.Registry64))
		using (var key = machine.OpenSubKey(@"SOFTWARE\ASCON\KOMPAS-3D"))
			foreach (var name in key == null ? new string[0] : key.GetSubKeyNames())
			{
				int version;
				if (!int.TryParse(name, out version))
					continue;
				string folder;
				using (var entry = key.OpenSubKey(name))
					folder = entry.GetValue("InstallPath") as string;
				if (folder == null || !Directory.Exists(IOPath.Combine(folder, "Bin")))
					continue;
				// KOMPAS, its home and its study edition differ in the name of the program.
				foreach (var program in Directory.GetFiles(IOPath.Combine(folder, "Bin"), "*.exe").Where(p => Regex.IsMatch(IOPath.GetFileName(p), "^(KOMPAS|kStudy|kHome|kLT)\\.exe$", RegexOptions.IgnoreCase)))
				{
					var target = new KompasTarget { program = program, list = IOPath.Combine(Root, name, IOPath.GetFileNameWithoutExtension(program) + ".kit.config"),
						Id = "kompas:" + name + ":" + IOPath.GetFileNameWithoutExtension(program), Name = IOPath.GetFileName(folder.TrimEnd('\\')) };
					if (!target.Name.StartsWith("KOMPAS", StringComparison.OrdinalIgnoreCase))
						target.Name = "KOMPAS-3D v" + name;
					if (version < Oldest)
					{
						target.Usable = target.Recommended = false;
						target.Note = "needs KOMPAS-3D v" + Oldest + " or newer";
					}
					else if (!File.Exists(target.list))
					{
						target.Usable = target.Recommended = false;
						target.Note = "start it once first";
					}
					else if (version != Made)
					{
						target.Recommended = false;
						target.Note = "not tested";
					}
					found.Add(target);
				}
			}
		return found.OrderByDescending(t => t.Id);
	}

	XmlDocument Read()
	{
		var document = new XmlDocument { PreserveWhitespace = true };
		document.Load(list);
		return document;
	}

	static XmlElement Entry(XmlDocument document)
	{
		return document.SelectSingleNode("/Kit_Config/Groups/Group/Application[@id='Octa']") as XmlElement;
	}

	void Write(XmlDocument document)
	{
		// The list as it was before Octa stays next to it.
		var before = list + ".before-octa";
		if (!File.Exists(before))
			File.Copy(list, before);
		var next = list + ".new";
		using (var writer = new StreamWriter(next, false, Encoding.Unicode))
			document.Save(writer);
		File.Replace(next, list, null);
	}

	public override bool Connected
	{
		get
		{
			try
			{
				return File.Exists(list) && Entry(Read()) != null;
			}
			catch (XmlException)
			{
				return false;
			}
		}
	}

	public override void Connect(string installed)
	{
		var document = Read();
		var group = document.SelectSingleNode("/Kit_Config/Groups/Group") as XmlElement;
		if (group == null)
			throw new IOException("The list of applications of " + Name + " has an unknown form: " + list);
		// The same library attached by hand would appear twice.
		foreach (XmlElement other in document.SelectNodes("/Kit_Config/Groups/Group/Application").Cast<XmlElement>().ToArray())
			if (other.GetAttribute("id") != "Octa" && other.GetAttribute("path").EndsWith("\\" + Library, StringComparison.OrdinalIgnoreCase))
				other.ParentNode.RemoveChild(other);
		var entry = Entry(document);
		if (entry == null)
		{
			entry = document.CreateElement("Application");
			group.AppendChild(document.CreateWhitespace("\t"));
			group.AppendChild(entry);
			group.AppendChild(document.CreateWhitespace("\r\n\t\t"));
		}
		entry.SetAttribute("libType", "lbt_rtw_ocx");
		entry.SetAttribute("path", IOPath.Combine(installed, Library));
		entry.SetAttribute("id", "Octa");
		entry.SetAttribute("libName", "Octa");
		entry.SetAttribute("displayName", "Octa");
		entry.SetAttribute("autostart", "true");
		Write(document);
	}

	public override void Disconnect()
	{
		if (!Connected)
			return;
		var document = Read();
		var entry = Entry(document);
		var space = entry.NextSibling as XmlWhitespace;
		if (space != null && entry.PreviousSibling is XmlWhitespace)
			entry.ParentNode.RemoveChild(entry.PreviousSibling);
		entry.ParentNode.RemoveChild(entry);
		Write(document);
	}

	// It writes its list when it closes, which would undo ours.
	public override bool Running { get { return Process.GetProcessesByName(IOPath.GetFileNameWithoutExtension(program)).Length > 0; } }

	public override string Program { get { return program; } }

	public override string Hint { get { return "KOMPAS-3D: open a part or an assembly, then Applications, Octa, Live Viewer."; } }
}

}
