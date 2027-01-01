// Installer of Octa: one file with the plugins inside. Everything goes into one folder, and the programs chosen
// are told where it is, see Targets.cs. The same program updates and removes it later.
//
//   OctaSetup.exe [/silent] [/uninstall] [/folder=PATH] [/programs=ID,ID] [/prefs=PATH] [/ascon=PATH] [/keep=0|1]
//
// /programs: as in "cinema:Maxon Cinema 4D 2024_1A2B3C4D,kompas:24:kStudy". /prefs and /ascon: other folders of settings, for tests.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Net;
using System.Reflection;
using System.Text.RegularExpressions;
using System.Threading;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Shapes;
using System.Windows.Threading;
using Microsoft.Win32;
using IOPath = System.IO.Path;

[assembly: AssemblyTitle("Octa Setup")]
[assembly: AssemblyProduct("Octa")]
[assembly: AssemblyVersion(Octa.Product.Version + ".0")]
[assembly: AssemblyFileVersion(Octa.Product.Version + ".0")]

namespace Octa
{

// ---- What is installed where -------------------------------------------------------------------

static class Setup
{
	const string Uninstall = @"Software\Microsoft\Windows\CurrentVersion\Uninstall\Octa";
	const string UserFolder = "user", Tool = "OctaSetup.exe", Mark = "octa.version";

	public static string DefaultFolder
	{
		get { return IOPath.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Programs", "Octa"); }
	}

	// Folder and version of the present installation, or null.
	public static string InstalledFolder()
	{
		using (var key = Registry.CurrentUser.OpenSubKey(Uninstall))
		{
			var folder = key == null ? null : key.GetValue("InstallLocation") as string;
			return folder != null && File.Exists(IOPath.Combine(folder, Mark)) ? folder : null;
		}
	}

	public static string InstalledVersion(string folder)
	{
		return File.ReadAllText(IOPath.Combine(folder, Mark)).Trim();
	}

	// What was chosen last time, or what is recommended.
	public static List<string> Chosen(List<Target> targets)
	{
		using (var key = Registry.CurrentUser.OpenSubKey(Uninstall))
		{
			var before = InstalledFolder() == null ? null : key.GetValue("Programs") as string;
			if (before != null)
				return before.Split(new[] { ',' }, StringSplitOptions.RemoveEmptyEntries).ToList();
		}
		// Older versions only knew Cinema 4D and did not write down which.
		return targets.Where(t => t.Connected || t.Recommended).Select(t => t.Id).ToList();
	}

	// Programs that hold files of Octa or would undo what is changed.
	public static string Running(IEnumerable<Target> targets)
	{
		return targets.Where(t => t.Usable && t.Running).Select(t => t is CinemaTarget ? "Cinema 4D" : t.Name).FirstOrDefault();
	}

	public static bool IsLink(string path)
	{
		return Directory.Exists(path) && (File.GetAttributes(path) & FileAttributes.ReparsePoint) != 0;
	}

	// A folder can be used when it is new, empty or already ours.
	public static string Problem(string folder)
	{
		if (string.IsNullOrWhiteSpace(folder) || !IOPath.IsPathRooted(folder))
			return "Choose a full path.";
		if (Directory.Exists(folder) && !File.Exists(IOPath.Combine(folder, Mark)) && Directory.EnumerateFileSystemEntries(folder).Any())
			return "This folder has other files in it. Choose an empty one.";
		return null;
	}

	static void RemoveProgram(string folder)
	{
		if (!File.Exists(IOPath.Combine(folder, Mark)))
			return;
		foreach (var entry in new DirectoryInfo(folder).GetFileSystemInfos())
		{
			if (string.Equals(entry.Name, UserFolder, StringComparison.OrdinalIgnoreCase) || string.Equals(entry.Name, Tool, StringComparison.OrdinalIgnoreCase))
				continue;
			Delete(entry);
		}
	}

	// Links, such as one to a library on another drive, go without what they lead to.
	static void Delete(FileSystemInfo entry)
	{
		var directory = entry as DirectoryInfo;
		if (directory == null)
		{
			entry.Attributes = FileAttributes.Normal;
			entry.Delete();
			return;
		}
		if ((directory.Attributes & FileAttributes.ReparsePoint) == 0)
			foreach (var child in directory.GetFileSystemInfos())
				Delete(child);
		directory.Delete(false);
	}

	public static void Install(string folder, List<Target> targets, Action<double, string> progress)
	{
		folder = IOPath.GetFullPath(folder);
		var problem = Problem(folder);
		if (problem != null)
			throw new IOException(problem);
		if (targets.Count == 0)
			throw new IOException("Choose at least one program.");
		var before = InstalledFolder();
		progress(0.02, "Preparing");
		foreach (var place in new[] { before, folder }.Where(f => f != null).Distinct(StringComparer.OrdinalIgnoreCase))
			NetworkTarget.Stop(place);
		foreach (var target in Target.All().Where(t => t.Connected))
			target.Disconnect();
		if (Directory.Exists(folder))
			RemoveProgram(folder);
		Directory.CreateDirectory(folder);
		// Written first, so that a broken installation can still be repaired or removed.
		File.WriteAllText(IOPath.Combine(folder, Mark), Product.Version);
		using (var stream = Assembly.GetExecutingAssembly().GetManifestResourceStream("payload.zip"))
		using (var archive = new ZipArchive(stream, ZipArchiveMode.Read))
		{
			double total = Math.Max(archive.Entries.Sum(e => (double)e.Length), 1.0), done = 0.0;
			var root = folder.TrimEnd('\\') + "\\";
			foreach (var entry in archive.Entries)
			{
				var target = IOPath.GetFullPath(IOPath.Combine(folder, entry.FullName));
				if (!target.StartsWith(root, StringComparison.OrdinalIgnoreCase))
					throw new IOException("The package is damaged.");
				if (entry.Name.Length == 0)
				{
					Directory.CreateDirectory(target);
					continue;
				}
				Directory.CreateDirectory(IOPath.GetDirectoryName(target));
				entry.ExtractToFile(target, true);
				done += entry.Length;
				progress(0.05 + 0.85 * done / total, "Copying " + entry.Name);
			}
		}
		// Moving to another folder takes the user's files along.
		if (before != null && !string.Equals(before.TrimEnd('\\'), folder.TrimEnd('\\'), StringComparison.OrdinalIgnoreCase))
		{
			progress(0.92, "Moving your library");
			MoveUserFiles(IOPath.Combine(before, UserFolder), IOPath.Combine(folder, UserFolder));
			RemoveProgram(before);
			RemoveTool(before);
		}
		Directory.CreateDirectory(IOPath.Combine(folder, UserFolder, "library"));
		foreach (var target in targets)
		{
			progress(0.95, "Connecting " + target.Name);
			target.Connect(folder);
		}
		var self = Assembly.GetExecutingAssembly().Location;
		var tool = IOPath.Combine(folder, Tool);
		if (!string.Equals(self, tool, StringComparison.OrdinalIgnoreCase))
			File.Copy(self, tool, true);
		Register(folder, tool, targets);
		if (targets.Any(t => t is NetworkTarget))
			NetworkTarget.Start(folder);
		progress(1.0, "Done");
	}

	static void MoveUserFiles(string from, string to)
	{
		if (!Directory.Exists(from))
			return;
		if (!Directory.Exists(to))
			try
			{
				Directory.Move(from, to);
				return;
			}
			catch (IOException)
			{
				// Another drive: copy, and leave the originals where they are.
			}
		CopyMissing(from, to);
	}

	// Removes this program from a folder and the folder with it when nothing else is left.
	static void RemoveTool(string folder)
	{
		var tool = IOPath.Combine(folder, Tool);
		// It cannot delete itself while it runs; the shell does so a moment later.
		if (string.Equals(Assembly.GetExecutingAssembly().Location, tool, StringComparison.OrdinalIgnoreCase))
		{
			Process.Start(new ProcessStartInfo("cmd.exe", "/d /c ping -n 4 127.0.0.1 >nul & del /q \"" + tool + "\" & rmdir \"" + folder + "\"")
				{ CreateNoWindow = true, UseShellExecute = false, WorkingDirectory = IOPath.GetTempPath() });
			return;
		}
		if (File.Exists(tool))
			File.Delete(tool);
		if (Directory.Exists(folder) && !Directory.EnumerateFileSystemEntries(folder).Any())
			Directory.Delete(folder);
	}

	static void CopyMissing(string from, string to)
	{
		if (!Directory.Exists(from))
			return;
		Directory.CreateDirectory(to);
		foreach (var file in Directory.GetFiles(from))
			if (!File.Exists(IOPath.Combine(to, IOPath.GetFileName(file))))
				File.Copy(file, IOPath.Combine(to, IOPath.GetFileName(file)));
		foreach (var directory in Directory.GetDirectories(from))
			if (!IsLink(directory))
				CopyMissing(directory, IOPath.Combine(to, IOPath.GetFileName(directory)));
	}

	static void Register(string folder, string tool, List<Target> targets)
	{
		using (var key = Registry.CurrentUser.CreateSubKey(Uninstall))
		{
			key.SetValue("DisplayName", "Octa");
			key.SetValue("DisplayVersion", Product.Version);
			key.SetValue("Publisher", "Octa");
			key.SetValue("DisplayIcon", tool);
			key.SetValue("InstallLocation", folder);
			key.SetValue("Programs", string.Join(",", targets.Select(t => t.Id)));
			key.SetValue("UninstallString", "\"" + tool + "\" /uninstall");
			key.SetValue("QuietUninstallString", "\"" + tool + "\" /uninstall /silent");
			key.SetValue("ModifyPath", "\"" + tool + "\"");
			key.SetValue("URLInfoAbout", Product.Site);
			key.SetValue("EstimatedSize", (int)(new DirectoryInfo(folder).GetFiles("*", SearchOption.TopDirectoryOnly).Sum(f => f.Length) / 1024), RegistryValueKind.DWord);
		}
	}

	// keep: leave the user's library, textures and log.
	public static void Remove(string folder, bool keep, Action<double, string> progress)
	{
		foreach (var target in Target.All().Where(t => t.Connected))
		{
			progress(0.1, "Disconnecting " + target.Name);
			target.Disconnect();
		}
		progress(0.4, "Removing files");
		NetworkTarget.Stop(folder);
		// Scenes of other computers are of no use any more; with the rest go the connections to them.
		foreach (var part in keep ? new[] { "scenes", "received", "films", "incoming", "lists" } : new[] { "" })
			if (Directory.Exists(IOPath.Combine(NetworkTarget.Data, part)))
				Delete(new DirectoryInfo(IOPath.Combine(NetworkTarget.Data, part)));
		RemoveProgram(folder);
		var user = IOPath.Combine(folder, UserFolder);
		if (Directory.Exists(user))
		{
			var cache = IOPath.Combine(user, "pipeline.cache");
			if (File.Exists(cache))
				File.Delete(cache);
			if (!keep)
				Delete(new DirectoryInfo(user));
		}
		Registry.CurrentUser.DeleteSubKeyTree(Uninstall, false);
		RemoveTool(folder);
		progress(1.0, "Done");
	}
}

// ---- Updates -----------------------------------------------------------------------------------

class Release
{
	public string Version, Url;

	// The newest release on GitHub; null when there is none.
	public static Release Latest()
	{
		ServicePointManager.SecurityProtocol |= SecurityProtocolType.Tls12;
		string text;
		using (var client = new WebClient())
		{
			client.Headers.Add("User-Agent", "OctaSetup");
			try
			{
				text = client.DownloadString("https://api.github.com/repos/" + Product.Repository + "/releases/latest");
			}
			catch (WebException error)
			{
				var response = error.Response as HttpWebResponse;
				if (response != null && response.StatusCode == HttpStatusCode.NotFound)
					return null;
				throw;
			}
		}
		var tag = Regex.Match(text, "\"tag_name\"\\s*:\\s*\"v?([0-9]+(?:\\.[0-9]+){1,3})\"");
		var url = Regex.Match(text, "\"browser_download_url\"\\s*:\\s*\"(https://github\\.com/" + Regex.Escape(Product.Repository) + "/releases/download/[^\"]+/OctaSetup\\.exe)\"");
		return tag.Success && url.Success ? new Release { Version = tag.Groups[1].Value, Url = url.Groups[1].Value } : null;
	}

	public bool IsNewerThan(string version)
	{
		return new Version(Version) > new Version(version);
	}

	public string Download(Action<double, string> progress)
	{
		var target = IOPath.Combine(IOPath.GetTempPath(), "OctaSetup-" + Version + ".exe");
		using (var client = new WebClient())
		{
			client.Headers.Add("User-Agent", "OctaSetup");
			client.DownloadProgressChanged += (s, e) => progress(e.ProgressPercentage / 100.0, "Downloading " + Version);
			client.DownloadFileTaskAsync(new Uri(Url), target).GetAwaiter().GetResult();
		}
		return target;
	}
}

// ---- Window ------------------------------------------------------------------------------------

// The ghost of the logo drawn with characters, as on the site.
class Ghost : FrameworkElement
{
	static readonly Geometry Outline = Geometry.Parse("M445.6 264A55.6 55.6 0 0 0 342 236.2L308.3 295A16.2 16.2 0 0 0 322.3 319.6H337C346 319.6 349.8 325 351.6 333L353.2 340A17 17 0 0 0 382 349.6L391 340.8C397 335 404 335 410.5 338.8L421.5 345.6A15.6 15.6 0 0 0 445.6 332Z");
	const string Ramp = " .:/>10";
	readonly FormattedText[] letters = new FormattedText[Ramp.Length];
	// Windows can switch animations off; /still does the same for a test.
	static readonly bool Moves = SystemParameters.ClientAreaAnimation && !Environment.CommandLine.Contains("/still");
	readonly Random random = new Random(7);
	readonly Stopwatch clock = Stopwatch.StartNew();
	readonly List<double[]> cells = new List<double[]>();
	double size;
	Vector look;

	public Ghost()
	{
		var timer = new DispatcherTimer(TimeSpan.FromMilliseconds(45), DispatcherPriority.Background, (s, e) => InvalidateVisual(), Dispatcher);
		timer.IsEnabled = Moves;
	}

	public void LookAt(Point p)
	{
		var v = new Vector((p.X - ActualWidth / 2) / 500, (p.Y - ActualHeight / 2) / 350);
		look = v.Length > 1 ? v / v.Length : v;
	}

	void Prepare()
	{
		double scale = Math.Min(ActualWidth / 168, ActualHeight / 176);
		size = Math.Max(7, scale * 3.6);
		var face = new Typeface(new FontFamily("Consolas"), FontStyles.Normal, FontWeights.Bold, FontStretches.Normal);
		for (int i = 0; i < Ramp.Length; ++i)
			letters[i] = new FormattedText(Ramp[i].ToString(), System.Globalization.CultureInfo.InvariantCulture, FlowDirection.LeftToRight, face, size, Brushes.White, 1.0);
		double left = (ActualWidth - 140 * scale) / 2 - 306 * scale, top = (ActualHeight - 147 * scale) / 2 - 208.4 * scale;
		cells.Clear();
		for (double y = size / 2; y < ActualHeight; y += size * 0.98)
			for (double x = size / 3; x < ActualWidth; x += size * 0.62)
			{
				double gx = (x - left) / scale, gy = (y - top) / scale;
				if (Outline.FillContains(new Point(gx, gy)))
					cells.Add(new[] { x, y, gx, gy, random.NextDouble() });
			}
	}

	protected override void OnRenderSizeChanged(SizeChangedInfo info)
	{
		base.OnRenderSizeChanged(info);
		Prepare();
		// Without animation nothing else asks for a picture, and the first one is drawn before there is a size.
		InvalidateVisual();
	}

	protected override void OnRender(DrawingContext context)
	{
		double t = Moves ? clock.Elapsed.TotalSeconds : 9.0;
		double phase = t % 5.2, blink = phase < 0.18 && t > 1 ? Math.Max(0.08, Math.Abs(phase - 0.09) / 0.09) : 1.0;
		foreach (var c in cells)
		{
			if (c[4] > t / 1.4)
				continue;
			bool eye = false;
			foreach (var ex in new[] { 377.8, 418.0 })
			{
				double dx = (c[2] - ex - look.X * 5) / 13.5, dy = (c[3] - 276.8 - look.Y * 5) / (20 * blink);
				eye |= dx * dx + dy * dy < 1;
			}
			if (eye)
				continue;
			double d = Math.Sqrt((c[2] - 398) * (c[2] - 398) + (c[3] - 277) * (c[3] - 277));
			double wave = 0.5 + 0.5 * Math.Sin(d * 0.085 - t * 1.7), edge = Math.Min(1, Math.Max(0, 1.25 - d / 120));
			double v = Math.Min(0.999, 0.18 + 0.82 * (0.62 * wave + 0.38 * edge) + (c[4] - 0.5) * 0.12);
			var letter = letters[Math.Max(1, (int)(v * Ramp.Length))];
			context.DrawText(letter, new Point(c[0] - letter.Width / 2, c[1] - letter.Height / 2));
		}
	}
}

class MainWindow : Window
{
	static readonly Brush Ink = Solid(0x0b, 0x0b, 0x0b), Hot = Solid(0xff, 0x4d, 0x00), Paper = Brushes.White, Quiet = Solid(0xb4, 0xb4, 0xb0), Edge = Solid(0x3a, 0x3a, 0x38);
	// The dotted face of the website travels inside the program.
	static readonly FontFamily Display = new FontFamily(new Uri("pack://application:,,,/"), "./#Bitcount Single Open Default, Bahnschrift"), Text = new FontFamily("Segoe UI");
	const string LogoPath = "F0 M445.6 264A55.6 55.6 0 0 0 342 236.2L308.3 295A16.2 16.2 0 0 0 322.3 319.6H337C346 319.6 349.8 325 351.6 333L353.2 340A17 17 0 0 0 382 349.6L391 340.8C397 335 404 335 410.5 338.8L421.5 345.6A15.6 15.6 0 0 0 445.6 332ZM363.5 276.8a14.3 20.6 0 1 1 28.6 0a14.3 20.6 0 1 1-28.6 0ZM403.7 276.8a14.3 20.6 0 1 1 28.6 0a14.3 20.6 0 1 1-28.6 0Z";

	readonly StackPanel page = new StackPanel { VerticalAlignment = VerticalAlignment.Bottom };
	readonly Ghost ghost = new Ghost();
	readonly bool removing;
	Release update;
	string folder;
	bool busy;
	List<Target> targets;
	HashSet<string> chosen;

	static Brush Solid(byte r, byte g, byte b)
	{
		var brush = new SolidColorBrush(Color.FromRgb(r, g, b));
		brush.Freeze();
		return brush;
	}

	public MainWindow(string folder, bool removing)
	{
		this.folder = folder ?? Setup.InstalledFolder() ?? Setup.DefaultFolder;
		this.removing = removing;
		targets = Target.All();
		chosen = new HashSet<string>(Setup.Chosen(targets));
		Title = "Octa Setup";
		Width = 920;
		Height = 600;
		WindowStyle = WindowStyle.None;
		ResizeMode = ResizeMode.CanMinimize;
		WindowStartupLocation = WindowStartupLocation.CenterScreen;
		Resources = Look.Load();
		Background = Ink;
		Foreground = Paper;
		FontFamily = Text;
		FontSize = 15;
		UseLayoutRounding = true;
		TextOptions.SetTextFormattingMode(this, TextFormattingMode.Display);
		Icon = Logo(64);

		var grid = new Grid();
		grid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(400) });
		grid.ColumnDefinitions.Add(new ColumnDefinition());
		var card = new Border { Background = Hot, Child = ghost, Padding = new Thickness(18) };
		grid.Children.Add(card);
		var right = new Grid { Margin = new Thickness(40, 26, 40, 36) };
		Grid.SetColumn(right, 1);
		var top = new DockPanel { VerticalAlignment = VerticalAlignment.Top, LastChildFill = false };
		var close = Flat("Close", () => Close());
		var minimize = Flat("Minimize", () => WindowState = WindowState.Minimized);
		DockPanel.SetDock(close, Dock.Right);
		DockPanel.SetDock(minimize, Dock.Right);
		minimize.Margin = new Thickness(0, 0, 18, 0);
		top.Children.Add(new TextBlock { Text = "Version " + Product.Version, Foreground = Quiet, VerticalAlignment = VerticalAlignment.Center });
		top.Children.Add(close);
		top.Children.Add(minimize);
		right.Children.Add(top);
		right.Children.Add(page);
		grid.Children.Add(right);
		Content = grid;

		MouseLeftButtonDown += (s, e) => { if (e.ButtonState == MouseButtonState.Pressed) DragMove(); };
		MouseMove += (s, e) => ghost.LookAt(e.GetPosition(ghost));
		KeyDown += (s, e) => { if (e.Key == Key.Escape) Close(); };
		Closing += (s, e) => e.Cancel = busy;
		if (removing)
			ShowRemove();
		else
			ShowStart();
	}

	static ImageSource Logo(int pixels)
	{
		var visual = new DrawingVisual();
		using (var context = visual.RenderOpen())
		{
			context.DrawRectangle(Hot, null, new Rect(0, 0, pixels, pixels));
			double scale = pixels / 190.0;
			context.PushTransform(new MatrixTransform(scale, 0, 0, scale, -281 * scale, -187 * scale));
			context.DrawGeometry(Paper, null, Geometry.Parse(LogoPath));
		}
		var bitmap = new System.Windows.Media.Imaging.RenderTargetBitmap(pixels, pixels, 96, 96, PixelFormats.Pbgra32);
		bitmap.Render(visual);
		return bitmap;
	}

	// ---- Parts

	void Begin(string headline, string text)
	{
		page.Children.Clear();
		page.Children.Add(new TextBlock { Text = headline, FontFamily = Display, FontWeight = FontWeights.Medium, FontSize = 66, LineHeight = 62, LineStackingStrategy = LineStackingStrategy.BlockLineHeight, TextWrapping = TextWrapping.Wrap });
		if (text != null)
			page.Children.Add(new TextBlock { Text = text, TextWrapping = TextWrapping.Wrap, Margin = new Thickness(0, 14, 0, 0), LineHeight = 22 });
	}

	static ControlTemplate Plate(double padX, double padY)
	{
		var border = new FrameworkElementFactory(typeof(Border), "plate");
		border.SetValue(Border.BackgroundProperty, new TemplateBindingExtension(Control.BackgroundProperty));
		border.SetValue(Border.BorderBrushProperty, new TemplateBindingExtension(Control.BorderBrushProperty));
		border.SetValue(Border.BorderThicknessProperty, new TemplateBindingExtension(Control.BorderThicknessProperty));
		border.SetValue(Border.PaddingProperty, new Thickness(padX, padY, padX, padY));
		var content = new FrameworkElementFactory(typeof(ContentPresenter));
		content.SetValue(FrameworkElement.HorizontalAlignmentProperty, HorizontalAlignment.Center);
		content.SetValue(FrameworkElement.VerticalAlignmentProperty, VerticalAlignment.Center);
		border.AppendChild(content);
		var template = new ControlTemplate(typeof(Button)) { VisualTree = border };
		return template;
	}

	static Button Styled(string text, Brush back, Brush fore, Brush hoverBack, Brush hoverFore, Thickness line, Action action)
	{
		var button = new Button { Content = text, Template = Plate(22, 13), Background = back, Foreground = fore, BorderBrush = Paper, BorderThickness = line,
			FontFamily = Display, FontWeight = FontWeights.Medium, FontSize = 21, Cursor = Cursors.Hand, Margin = new Thickness(0, 0, 12, 0) };
		button.MouseEnter += (s, e) => { button.Background = hoverBack; button.Foreground = hoverFore; };
		button.MouseLeave += (s, e) => { button.Background = back; button.Foreground = fore; };
		button.Click += (s, e) => action();
		return button;
	}

	static Button Primary(string text, Action action)
	{
		var button = Styled(text, Hot, Ink, Paper, Ink, new Thickness(0), action);
		button.IsDefault = true;
		return button;
	}

	static Button Second(string text, Action action)
	{
		return Styled(text, Brushes.Transparent, Paper, Paper, Ink, new Thickness(2), action);
	}

	static Button Flat(string text, Action action)
	{
		var button = new Button { Content = text, Template = Plate(0, 2), Background = Brushes.Transparent, Foreground = Quiet, BorderThickness = new Thickness(0), Cursor = Cursors.Hand };
		button.MouseEnter += (s, e) => button.Foreground = Hot;
		button.MouseLeave += (s, e) => button.Foreground = Quiet;
		button.Click += (s, e) => action();
		return button;
	}

	void Buttons(params Button[] buttons)
	{
		// All of one width, with the same space between them.
		const double gap = 12, air = 8, room = 440;
		double widest = 0;
		foreach (var b in buttons)
		{
			b.Margin = new Thickness(0);
			b.Measure(new Size(double.PositiveInfinity, double.PositiveInfinity));
			widest = Math.Max(widest, b.DesiredSize.Width);
		}
		int columns = buttons.Length;
		double tight = widest - 2 * (22 - air);
		// Full lines only.
		while (columns > 1 && (buttons.Length % columns != 0 || columns * tight + (columns - 1) * gap > room))
			--columns;
		double width = Math.Min(widest, Math.Floor((room - (columns - 1) * gap) / columns));
		if (buttons.Length > 2)
			width = Math.Floor((room - (columns - 1) * gap) / columns);
		var rows = new StackPanel { Margin = new Thickness(0, 26, 0, 0) };
		StackPanel row = null;
		for (int i = 0; i < buttons.Length; ++i)
		{
			bool first = i % columns == 0;
			if (first)
				rows.Children.Add(row = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(0, i == 0 ? 0 : gap, 0, 0) });
			var b = buttons[i];
			b.Template = Plate(0, 13);
			b.Width = width;
			b.Height = 56;
			b.Margin = new Thickness(first ? 0 : gap, 0, 0, 0);
			row.Children.Add(b);
		}
		page.Children.Add(rows);
	}

	void Say(string text)
	{
		page.Children.Add(new TextBlock { Text = text, TextWrapping = TextWrapping.Wrap, Foreground = Hot, FontWeight = FontWeights.SemiBold, Margin = new Thickness(0, 14, 0, 0) });
	}

	// ---- Pages

	void ShowStart(string message = null)
	{
		var installed = Setup.InstalledFolder();
		if (installed != null)
		{
			ShowInstalled(installed, message);
			return;
		}
		Begin("Install Octa", "Unbiased spectral GPU renderer.");
		Programs();
		var row = new DockPanel { Margin = new Thickness(0, 20, 0, 0) };
		var browse = Flat("Change", Browse);
		DockPanel.SetDock(browse, Dock.Right);
		browse.Margin = new Thickness(16, 0, 0, 0);
		row.Children.Add(browse);
		var path = new TextBlock { Text = folder, TextTrimming = TextTrimming.CharacterEllipsis, ToolTip = folder, VerticalAlignment = VerticalAlignment.Center };
		row.Children.Add(new Border { BorderBrush = Edge, BorderThickness = new Thickness(0, 0, 0, 2), Padding = new Thickness(0, 6, 0, 8), Child = path });
		page.Children.Add(row);
		if (message != null)
			Say(message);
		Buttons(Primary("Install", () => Run("Installing", p => Setup.Install(folder, Wanted(), p), ShowDone)));
	}

	// A line for every program that was found.
	void Programs()
	{
		var list = new StackPanel { Margin = new Thickness(0, 16, 0, 0) };
		foreach (var target in targets)
		{
			var t = target;
			var box = new CheckBox { IsChecked = t.Usable && chosen.Contains(t.Id), IsEnabled = t.Usable, Foreground = t.Usable ? Paper : Quiet, Margin = new Thickness(0, 5, 0, 5), VerticalContentAlignment = VerticalAlignment.Center,
				Content = new TextBlock { Text = t.Name + (t.Note == null ? "" : ", " + t.Note), Margin = new Thickness(0) } };
			box.Checked += (s, e) => chosen.Add(t.Id);
			box.Unchecked += (s, e) => chosen.Remove(t.Id);
			list.Children.Add(box);
		}
		if (targets.All(t => t is NetworkTarget))
			list.Children.Add(new TextBlock { Text = "Neither Cinema 4D nor KOMPAS-3D was found. This computer can still help others.", Foreground = Hot, TextWrapping = TextWrapping.Wrap });
		page.Children.Add(new ScrollViewer { Content = list, MaxHeight = 170, VerticalScrollBarVisibility = ScrollBarVisibility.Auto });
	}

	List<Target> Wanted()
	{
		return targets.Where(t => t.Usable && chosen.Contains(t.Id)).ToList();
	}

	void Browse()
	{
		using (var dialog = new System.Windows.Forms.FolderBrowserDialog { Description = "Folder for Octa", ShowNewFolderButton = true })
			if (dialog.ShowDialog() == System.Windows.Forms.DialogResult.OK)
			{
				var chosen = dialog.SelectedPath;
				folder = Setup.Problem(chosen) == null ? chosen : IOPath.Combine(chosen, "Octa");
				ShowStart(Setup.Problem(folder));
			}
	}

	void ShowInstalled(string installed, string message)
	{
		var version = Setup.InstalledVersion(installed);
		folder = installed;
		bool newer = new Version(Product.Version) > new Version(version);
		Begin(newer ? "Update to " + Product.Version : "Octa " + version, (newer ? "Version " + version + " is installed in " : "Installed in ") + installed + ". Your library is kept when you update or change something.");
		Programs();
		if (message != null)
			Say(message);
		var status = new TextBlock { Foreground = Quiet, Margin = new Thickness(0, 14, 0, 0) };
		Action install = () => Run(newer ? "Updating" : "Installing", p => Setup.Install(installed, Wanted(), p), ShowDone);
		if (newer)
			Buttons(Primary("Update", install), Second("Uninstall", ShowRemove));
		else
		{
			page.Children.Add(status);
			if (update != null)
				status.Text = "Version " + update.Version + " is available.";
			var check = Primary("Update", (Action)(() => { if (update == null) Check(status); else Fetch(); }));
			Buttons(check, Second("Apply", install), Second("Uninstall", ShowRemove));
		}
	}

	async void Check(TextBlock status)
	{
		status.Text = "Checking";
		try
		{
			var latest = await Task.Run(() => Release.Latest());
			if (latest != null && latest.IsNewerThan(Setup.InstalledVersion(folder)))
			{
				update = latest;
				ShowStart();
			}
			else
				status.Text = "You have the latest version.";
		}
		catch (Exception error)
		{
			status.Text = "GitHub could not be reached: " + error.Message;
		}
	}

	void Fetch()
	{
		string file = null;
		Run("Downloading", p => file = update.Download(p), () =>
		{
			Process.Start(new ProcessStartInfo(file) { UseShellExecute = true });
			Close();
		});
	}

	void ShowRemove()
	{
		var installed = Setup.InstalledFolder();
		if (installed == null)
		{
			Begin("Not installed", "There is no Octa to remove.");
			Buttons(Primary("Close", Close));
			return;
		}
		Begin("Uninstall Octa", "Octa leaves all programs it was connected with. Scenes and models are not touched.");
		var keep = new CheckBox { Content = "Keep my library, textures and log", IsChecked = true, Margin = new Thickness(0, 18, 0, 0) };
		page.Children.Add(keep);
		Buttons(Primary("Uninstall", () => { bool k = keep.IsChecked == true; Run("Removing", p => Setup.Remove(installed, k, p), () => ShowRemoved(k, installed)); }),
			Second(removing ? "Cancel" : "Back", () => { if (removing) Close(); else ShowStart(); }));
	}

	void ShowRemoved(bool kept, string installed)
	{
		Begin("Removed", kept ? "Your library is still in " + IOPath.Combine(installed, "user") + "." : "Nothing is left on this computer.");
		Buttons(Primary("Close", Close));
	}

	void ShowDone()
	{
		var used = Wanted();
		Begin("Ready", string.Join("\n", used.Select(t => t.Hint).Distinct()) + "\n\nStart now:");
		var start = used.Where(t => t.Program != null).GroupBy(t => t.GetType()).Select(g => g.First())
			.Select(t => Second(t is CinemaTarget ? "Cinema 4D" : t is NetworkTarget ? t.Name : "KOMPAS-3D", () => { Process.Start(new ProcessStartInfo(t.Program) { UseShellExecute = true }); Close(); }));
		Buttons(start.Concat(new[] { Primary("Close", Close) }).ToArray());
	}

	// Does the work next to the window and shows how far it is.
	async void Run(string headline, Action<Action<double, string>> work, Action then)
	{
		var open = headline == "Downloading" ? null : Setup.Running(targets.Where(t => t.Connected || chosen.Contains(t.Id)));
		if (open != null)
		{
			ShowStart("Close " + open + " first, then try again.");
			return;
		}
		Begin(headline, null);
		var fill = new Rectangle { Fill = Hot, HorizontalAlignment = HorizontalAlignment.Left, Width = 0 };
		var track = new Grid { Height = 8, Background = Edge, Margin = new Thickness(0, 26, 0, 12) };
		track.Children.Add(fill);
		var status = new TextBlock { Foreground = Quiet, TextTrimming = TextTrimming.CharacterEllipsis };
		page.Children.Add(track);
		page.Children.Add(status);
		Action<double, string> progress = (share, text) => Dispatcher.BeginInvoke((Action)(() =>
		{
			fill.Width = track.ActualWidth * Math.Min(1.0, share);
			status.Text = text;
		}));
		busy = true;
		string failure = null;
		try
		{
			await Task.Run(() => work(progress));
			await Task.Delay(250);
		}
		catch (Exception error)
		{
			failure = error.Message;
		}
		busy = false;
		if (failure == null)
			then();
		else
			ShowStart(failure);
	}
}

static class Program
{
	[STAThread]
	static int Main(string[] arguments)
	{
		Func<string, string> option = name => arguments.Where(a => a.StartsWith("/" + name + "=", StringComparison.OrdinalIgnoreCase)).Select(a => a.Substring(name.Length + 2).Trim('"')).FirstOrDefault();
		Func<string, bool> flag = name => arguments.Any(a => string.Equals(a, "/" + name, StringComparison.OrdinalIgnoreCase));
		if (option("prefs") != null)
			CinemaTarget.Root = option("prefs");
		if (option("ascon") != null)
			KompasTarget.Root = option("ascon");
		if (!flag("silent"))
		{
			new Application().Run(new MainWindow(option("folder"), flag("uninstall")));
			return 0;
		}
		try
		{
			var all = Target.All();
			var chosen = option("programs") != null ? option("programs").Split(',').ToList() : Setup.Chosen(all);
			var targets = all.Where(t => t.Usable && chosen.Contains(t.Id)).ToList();
			var open = option("prefs") == null && option("ascon") == null ? Setup.Running(all.Where(t => t.Connected || chosen.Contains(t.Id))) : null;
			if (open != null)
				throw new IOException(open + " is running.");
			var folder = option("folder") ?? Setup.InstalledFolder();
			if (flag("uninstall"))
			{
				if (folder != null)
					Setup.Remove(folder, option("keep") != "0", (share, text) => { });
			}
			else
				Setup.Install(folder ?? Setup.DefaultFolder, targets, (share, text) => { });
			return 0;
		}
		catch (Exception error)
		{
			File.WriteAllText(IOPath.Combine(IOPath.GetTempPath(), "OctaSetup.log"), error.ToString());
			return 1;
		}
	}
}

}
