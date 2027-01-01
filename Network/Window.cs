// The window of Octa Network and its symbol next to the clock.
using System;
using System.Collections.Generic;
using System.Linq;
using System.Reflection;
using System.Threading;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Shapes;
using System.Windows.Threading;
using Microsoft.Win32;
using Forms = System.Windows.Forms;

namespace Octa
{

// The menu next to the clock.
class MenuLook : Forms.ToolStripProfessionalRenderer
{
	class Colors : Forms.ProfessionalColorTable
	{
		static readonly System.Drawing.Color Card = System.Drawing.Color.FromArgb(0x17, 0x17, 0x17), Edge = System.Drawing.Color.FromArgb(0x3a, 0x3a, 0x38), Hot = System.Drawing.Color.FromArgb(0xff, 0x4d, 0x00);
		public override System.Drawing.Color ToolStripDropDownBackground { get { return Card; } }
		public override System.Drawing.Color ImageMarginGradientBegin { get { return Card; } }
		public override System.Drawing.Color ImageMarginGradientMiddle { get { return Card; } }
		public override System.Drawing.Color ImageMarginGradientEnd { get { return Card; } }
		public override System.Drawing.Color MenuBorder { get { return Edge; } }
		public override System.Drawing.Color MenuItemBorder { get { return Hot; } }
		public override System.Drawing.Color MenuItemSelected { get { return Hot; } }
		public override System.Drawing.Color SeparatorDark { get { return Edge; } }
		public override System.Drawing.Color SeparatorLight { get { return Card; } }
	}

	public MenuLook() : base(new Colors()) { RoundedEdges = false; }

	protected override void OnRenderItemText(Forms.ToolStripItemTextRenderEventArgs e)
	{
		e.TextColor = System.Drawing.Color.White;
		base.OnRenderItemText(e);
	}

	protected override void OnRenderItemCheck(Forms.ToolStripItemImageRenderEventArgs e)
	{
		var r = e.ImageRectangle;
		using (var hot = new System.Drawing.SolidBrush(System.Drawing.Color.FromArgb(0xff, 0x4d, 0x00)))
			e.Graphics.FillRectangle(hot, r);
		e.Graphics.SmoothingMode = System.Drawing.Drawing2D.SmoothingMode.AntiAlias;
		using (var pen = new System.Drawing.Pen(System.Drawing.Color.White, r.Width / 9f))
			e.Graphics.DrawLines(pen, new[] { new System.Drawing.PointF(r.X + r.Width * 0.22f, r.Y + r.Height * 0.52f), new System.Drawing.PointF(r.X + r.Width * 0.42f, r.Y + r.Height * 0.72f), new System.Drawing.PointF(r.X + r.Width * 0.78f, r.Y + r.Height * 0.28f) });
	}
}

// Eight cells for a code. What is typed or pasted goes into an invisible field above them.
class CodeCells : Grid
{
	public const int Count = 8;
	static readonly Brush Ink = new SolidColorBrush(Color.FromRgb(0x0b, 0x0b, 0x0b)), Edge = new SolidColorBrush(Color.FromRgb(0x3a, 0x3a, 0x38)), Hot = new SolidColorBrush(Color.FromRgb(0xff, 0x4d, 0x00));
	readonly Border[] cells = new Border[Count];
	readonly TextBlock[] letters = new TextBlock[Count];
	readonly TextBox input = new TextBox { Opacity = 0, Cursor = Cursors.IBeam, CharacterCasing = CharacterCasing.Upper };
	public event Action Filled = delegate { }, Edited = delegate { };

	// shown: a code to read, or null for one to type.
	public CodeCells(string shown = null)
	{
		HorizontalAlignment = HorizontalAlignment.Left;
		var row = new StackPanel { Orientation = Orientation.Horizontal };
		for (int i = 0; i < Count; ++i)
		{
			if (i == Count / 2)
				row.Children.Add(new Border { Width = 12, Height = 2, Background = Edge, Margin = new Thickness(6, 0, 12, 0), VerticalAlignment = VerticalAlignment.Center });
			letters[i] = new TextBlock { FontFamily = new FontFamily("Consolas"), FontWeight = FontWeights.Bold, FontSize = 28, Foreground = shown == null ? Brushes.White : Hot, HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center };
			cells[i] = new Border { Width = 42, Height = 52, Margin = new Thickness(0, 0, i == Count - 1 ? 0 : 6, 0), Background = Ink, BorderBrush = Edge, BorderThickness = new Thickness(1), Child = letters[i] };
			row.Children.Add(cells[i]);
		}
		Children.Add(row);
		if (shown != null)
		{
			Put(Plain(shown));
			return;
		}
		System.Windows.Automation.AutomationProperties.SetName(input, "Code");
		Children.Add(input);
		input.TextChanged += (s, e) =>
		{
			var plain = Plain(input.Text);
			if (plain != input.Text)
			{
				input.Text = plain;         // comes here again
				input.CaretIndex = plain.Length;
				return;
			}
			Put(plain);
			Edited();
			if (plain.Length == Count)
				Filled();
		};
		// Typing always goes on at the end.
		input.SelectionChanged += (s, e) =>
		{
			if (input.SelectionLength == 0 && input.CaretIndex != input.Text.Length)
				input.CaretIndex = input.Text.Length;
		};
		input.GotKeyboardFocus += (s, e) => Put(input.Text);
		input.LostKeyboardFocus += (s, e) => Put(input.Text);
	}

	public string Code { get { return input.Text; } }

	public void Start() { Dispatcher.BeginInvoke(new Action(() => input.Focus()), DispatcherPriority.Input); }

	public void Clear()
	{
		input.Text = "";
		Start();
	}

	// Only what codes consist of: no dash, no spaces.
	static string Plain(string text)
	{
		return new string(text.ToUpperInvariant().Where(c => Octa.Code.Letters.IndexOf(c) >= 0).Take(Count).ToArray());
	}

	void Put(string text)
	{
		for (int i = 0; i < Count; ++i)
		{
			letters[i].Text = i < text.Length ? text[i].ToString() : "";
			cells[i].BorderBrush = input.IsKeyboardFocused && i == Math.Min(text.Length, Count - 1) ? Hot : i < text.Length ? Brushes.White : Edge;
		}
	}
}

class MainWindow : Window
{
	static readonly Brush Ink = Solid(0x0b, 0x0b, 0x0b), Hot = Solid(0xff, 0x4d, 0x00), Paper = Brushes.White, Quiet = Solid(0xb4, 0xb4, 0xb0), Edge = Solid(0x3a, 0x3a, 0x38), Card = Solid(0x17, 0x17, 0x17);
	static readonly FontFamily Display = new FontFamily(new Uri("pack://application:,,,/"), "./#Bitcount Single Open Default, Bahnschrift"), Plain = new FontFamily("Segoe UI");
	const string Run = @"Software\Microsoft\Windows\CurrentVersion\Run", RunName = "Octa Network";

	readonly Service service;
	readonly Action quit;
	readonly Forms.NotifyIcon symbol;
	readonly StackPanel computers = new StackPanel(), strangers = new StackPanel(), pairing = new StackPanel();
	readonly TextBlock own = Line("", 14, Quiet), reach = Line("", 13, Hot);
	readonly TextBlock power = Line("", 13, Paper);
	string shown = "";

	[System.Runtime.InteropServices.DllImport("dwmapi.dll")] static extern int DwmSetWindowAttribute(IntPtr window, int attribute, ref int value, int size);

	static Brush Solid(byte r, byte g, byte b)
	{
		var brush = new SolidColorBrush(Color.FromRgb(r, g, b));
		brush.Freeze();
		return brush;
	}

	public MainWindow(Service service, Action quit)
	{
		this.service = service;
		this.quit = quit;
		Title = "Octa Network";
		Width = 620;
		Height = 760;
		MinWidth = 480;
		MinHeight = 420;
		Resources = Look.Load();
		Background = Ink;
		Foreground = Paper;
		FontFamily = Plain;
		FontSize = 14;
		UseLayoutRounding = true;
		WindowStartupLocation = WindowStartupLocation.CenterScreen;
		var icon = System.Drawing.Icon.ExtractAssociatedIcon(Assembly.GetExecutingAssembly().Location);
		Icon = System.Windows.Interop.Imaging.CreateBitmapSourceFromHIcon(icon.Handle, Int32Rect.Empty, System.Windows.Media.Imaging.BitmapSizeOptions.FromEmptyOptions());

		var page = new StackPanel { Margin = new Thickness(28, 22, 28, 28) };
		page.Children.Add(Title2("This computer"));
		page.Children.Add(ThisComputer());
		page.Children.Add(Title2("Your computers"));
		page.Children.Add(computers);
		page.Children.Add(Title2("Add a computer"));
		page.Children.Add(pairing);
		page.Children.Add(strangers);
		Content = new ScrollViewer { Content = page, VerticalScrollBarVisibility = ScrollBarVisibility.Auto };
		ShowPairing();
		SourceInitialized += (s, e) =>
		{
			// A dark title, where Windows knows it.
			int dark = 1;
			DwmSetWindowAttribute(new System.Windows.Interop.WindowInteropHelper(this).Handle, 20, ref dark, 4);
		};

		symbol = new Forms.NotifyIcon { Icon = icon, Text = "Octa Network", Visible = true };
		symbol.MouseClick += (s, e) =>
		{
			if (e.Button == Forms.MouseButtons.Left)
				Appear();
		};
		var menu = new Forms.ContextMenuStrip { Renderer = new MenuLook(), ForeColor = System.Drawing.Color.White, BackColor = System.Drawing.Color.FromArgb(0x17, 0x17, 0x17), ShowImageMargin = false, ShowCheckMargin = true };
		menu.Items.Add("Open", null, (s, e) => Appear());
		var sharing = new Forms.ToolStripMenuItem("Share this computer") { Checked = service.Settings.Share };
		sharing.Click += (s, e) =>
		{
			service.Settings.Share = !service.Settings.Share;
			service.Settings.Save();
			Refresh(true);
		};
		menu.Items.Add(sharing);
		menu.Opening += (s, e) => sharing.Checked = service.Settings.Share;
		menu.Items.Add(new Forms.ToolStripSeparator());
		menu.Items.Add("Quit", null, (s, e) => Leave());
		symbol.ContextMenuStrip = menu;

		Closing += (s, e) =>
		{
			// It keeps working next to the clock.
			e.Cancel = true;
			Hide();
		};
		var clock = new DispatcherTimer { Interval = TimeSpan.FromSeconds(1) };
		clock.Tick += (s, e) => Refresh(false);
		clock.Start();
		Refresh(true);
	}

	public void Leave()
	{
		symbol.Visible = false;
		quit();
	}

	public void Appear()
	{
		Show();
		if (WindowState == WindowState.Minimized)
			WindowState = WindowState.Normal;
		Activate();
	}

	// ---- Pieces ----

	static TextBlock Line(string text, double size, Brush color)
	{
		return new TextBlock { Text = text, FontSize = size, Foreground = color, TextWrapping = TextWrapping.Wrap };
	}

	static TextBlock Title2(string text)
	{
		return new TextBlock { Text = text, FontFamily = Display, FontWeight = FontWeights.Medium, FontSize = 30, Margin = new Thickness(0, 18, 0, 8) };
	}

	static Border Box(UIElement content)
	{
		return new Border { Background = Card, BorderBrush = Edge, BorderThickness = new Thickness(1), Padding = new Thickness(16, 12, 16, 12), Margin = new Thickness(0, 0, 0, 8), Child = content };
	}

	static Button Press(string text, Action action, bool strong = false)
	{
		var border = new FrameworkElementFactory(typeof(Border));
		border.SetBinding(Border.BackgroundProperty, new System.Windows.Data.Binding("Background") { RelativeSource = System.Windows.Data.RelativeSource.TemplatedParent });
		border.SetBinding(Border.BorderBrushProperty, new System.Windows.Data.Binding("BorderBrush") { RelativeSource = System.Windows.Data.RelativeSource.TemplatedParent });
		border.SetValue(Border.BorderThicknessProperty, new Thickness(1));
		border.SetValue(Border.PaddingProperty, new Thickness(14, 6, 14, 7));
		var inside = new FrameworkElementFactory(typeof(ContentPresenter));
		inside.SetValue(HorizontalAlignmentProperty, HorizontalAlignment.Center);
		border.AppendChild(inside);
		var button = new Button { Content = text, Template = new ControlTemplate(typeof(Button)) { VisualTree = border }, Background = strong ? Hot : Brushes.Transparent, BorderBrush = strong ? Hot : Edge, Foreground = Paper,
			Cursor = Cursors.Hand, VerticalAlignment = VerticalAlignment.Center };
		button.MouseEnter += (s, e) => button.BorderBrush = Paper;
		button.MouseLeave += (s, e) => button.BorderBrush = strong ? Hot : Edge;
		button.Click += (s, e) => action();
		return button;
	}

	static CheckBox Tick(string text, bool value, Action<bool> changed)
	{
		var box = new CheckBox { Content = text, IsChecked = value, Margin = new Thickness(0, 5, 0, 5) };
		box.Click += (s, e) => changed(box.IsChecked == true);
		return box;
	}

	static TextBox Field(string text, double width)
	{
		return new TextBox { Text = text, Width = width, VerticalAlignment = VerticalAlignment.Center };
	}

	static StackPanel Across(params UIElement[] parts)
	{
		var row = new StackPanel { Orientation = Orientation.Horizontal };
		foreach (var p in parts)
			row.Children.Add(p);
		return row;
	}

	// ---- This computer ----

	UIElement ThisComputer()
	{
		var all = new StackPanel();
		var name = Field(service.Settings.Name, 260);
		name.FontSize = 16;
		name.MaxLength = 40;
		name.LostFocus += (s, e) =>
		{
			var text = name.Text.Trim();
			service.Settings.Name = text.Length == 0 ? Environment.MachineName : text;
			name.Text = service.Settings.Name;
			service.Settings.Save();
		};
		name.HorizontalAlignment = HorizontalAlignment.Left;
		all.Children.Add(name);
		own.Margin = new Thickness(0, 8, 0, 6);
		all.Children.Add(own);
		all.Children.Add(reach);
		all.Children.Add(Tick("Share this computer with the others", service.Settings.Share, v => Set(s => s.Share = v)));
		all.Children.Add(Tick("Only when nobody uses it for three minutes", service.Settings.OnlyIdle, v => Set(s => s.OnlyIdle = v)));
		all.Children.Add(Tick("Start with Windows", StartsWithWindows, v => StartsWithWindows = v));

		var slider = new Slider { Minimum = 10, Maximum = 100, Value = service.Settings.Power, Width = 220, SmallChange = 5, LargeChange = 10, TickFrequency = 5, IsSnapToTickEnabled = true, VerticalAlignment = VerticalAlignment.Center, Margin = new Thickness(12, 0, 12, 0) };
		Action label = () => power.Text = (int)slider.Value + " %";
		slider.ValueChanged += (s, e) =>
		{
			label();
			service.Settings.Power = (int)slider.Value;
		};
		slider.PreviewMouseUp += (s, e) => service.Settings.Save();
		slider.LostFocus += (s, e) => service.Settings.Save();
		label();
		var share = Across(Line("Work of the graphics card", 14, Paper), slider, power);
		share.Margin = new Thickness(0, 6, 0, 2);
		all.Children.Add(share);

		ComboBox from = Hours(service.Settings.FromHour), to = Hours(service.Settings.ToHour);
		SelectionChangedEventHandler hours = (s, e) => Set(x =>
		{
			x.FromHour = from.SelectedIndex;
			x.ToHour = to.SelectedIndex;
		});
		from.SelectionChanged += hours;
		to.SelectionChanged += hours;
		var when = Across(Line("Between", 14, Paper), from, Line("and", 14, Paper), to, Line("(equal: always)", 13, Quiet));
		foreach (FrameworkElement part in when.Children)
			part.VerticalAlignment = VerticalAlignment.Center;
		when.Margin = new Thickness(0, 6, 0, 0);
		all.Children.Add(when);
		return Box(all);
	}

	static ComboBox Hours(int chosen)
	{
		var box = new ComboBox { Width = 84, Margin = new Thickness(10, 0, 10, 0) };
		for (int i = 0; i < 24; ++i)
			box.Items.Add(i.ToString("00") + ":00");
		box.SelectedIndex = Math.Max(0, Math.Min(chosen, 23));
		return box;
	}

	void Set(Action<Settings> change)
	{
		change(service.Settings);
		service.Settings.Save();
		Refresh(true);
	}

	static bool StartsWithWindows
	{
		get
		{
			using (var key = Registry.CurrentUser.OpenSubKey(Run))
				return key != null && key.GetValue(RunName) != null;
		}
		set
		{
			using (var key = Registry.CurrentUser.CreateSubKey(Run))
				if (value)
					key.SetValue(RunName, "\"" + Assembly.GetExecutingAssembly().Location + "\" /tray");
				else
					key.DeleteValue(RunName, false);
		}
	}

	// ---- Pairing ----

	void ShowPairing()
	{
		pairing.Children.Clear();
		pairing.Children.Add(Line("Start Octa Network on both computers. One shows a code, the other types it. They find each other in the same house and through Tailscale.", 13, Quiet));
		var buttons = Across(Press("Show a code", ShowCode, true), Press("Type an address", () => AskCode("", null)));
		((FrameworkElement)buttons.Children[1]).Margin = new Thickness(10, 0, 0, 0);
		buttons.Margin = new Thickness(0, 10, 0, 12);
		pairing.Children.Add(buttons);
	}

	void ShowCode()
	{
		var code = service.NewCode();
		pairing.Children.Clear();
		var all = new StackPanel();
		all.Children.Add(Line("Type this on the other computer within ten minutes:", 14, Quiet));
		all.Children.Add(new CodeCells(code) { Margin = new Thickness(0, 10, 0, 14) });
		var close = Press("Done", () =>
		{
			service.NoCode();
			ShowPairing();
		});
		close.HorizontalAlignment = HorizontalAlignment.Left;
		all.Children.Add(close);
		pairing.Children.Add(Box(all));
	}

	void AskCode(string address, string name)
	{
		pairing.Children.Clear();
		var all = new StackPanel();
		all.Children.Add(Line(name == null ? "Address of the other computer:" : "The code that " + name + " shows:", 14, Quiet));
		var where = Field(address, 220);
		var code = new CodeCells { Margin = new Thickness(0, 10, 0, 12) };
		var answer = Line("", 13, Hot);
		Button connect = null;
		Action go = async () =>
		{
			string to = where.Text.Trim(), typed = code.Code;
			if (!connect.IsEnabled)
				return;
			if (to.Length == 0 || typed.Length < CodeCells.Count)
			{
				answer.Visibility = Visibility.Visible;
				answer.Foreground = Hot;
				answer.Text = to.Length == 0 ? "The address is missing." : "The code has eight characters.";
				return;
			}
			connect.IsEnabled = false;
			answer.Visibility = Visibility.Visible;
			answer.Foreground = Quiet;
			answer.Text = "Connecting ..";
			var wrong = await Task.Run(() => service.Pair(to, typed));
			connect.IsEnabled = true;
			answer.Foreground = Hot;
			answer.Text = wrong ?? "";
			if (wrong == null)
				ShowPairing();
			else
				code.Clear();
			Refresh(true);
		};
		connect = Press("Connect", go, true);
		KeyEventHandler enter = (s, e) =>
		{
			if (e.Key == Key.Enter)
				go();
		};
		code.KeyDown += enter;
		where.KeyDown += enter;
		// The last letter connects.
		code.Filled += () =>
		{
			if (where.Text.Trim().Length > 0)
				go();
		};
		if (name == null)
		{
			where.HorizontalAlignment = HorizontalAlignment.Left;
			where.Margin = new Thickness(0, 8, 0, 12);
			all.Children.Add(where);
			all.Children.Add(Line("The code it shows:", 14, Quiet));
		}
		all.Children.Add(code);
		var row = Across(connect, Press("Cancel", ShowPairing));
		for (int i = 1; i < row.Children.Count; ++i)
			((FrameworkElement)row.Children[i]).Margin = new Thickness(8, 0, 0, 0);
		answer.Margin = new Thickness(0, 0, 0, 10);
		answer.Visibility = Visibility.Collapsed;
		code.Edited += () =>
		{
			if (code.Code.Length == 1)
				answer.Visibility = Visibility.Collapsed;       // the next try begins
		};
		all.Children.Add(answer);
		all.Children.Add(row);
		pairing.Children.Add(Box(all));
		if (name == null)
			where.Dispatcher.BeginInvoke(new Action(() => where.Focus()), DispatcherPriority.Input);
		else
			code.Start();
	}

	// ---- What changes ----

	void Refresh(bool force)
	{
		var reason = service.Reason;
		var whom = service.HelpsWhom;
		own.Text = whom != null ? "Rendering for " + whom + ", " + service.HelpedSamples + " samples" : reason == null ? "Ready to help" + (service.Gpu.Length > 0 ? ", " + service.Gpu : "") : "Does not help now: " + reason;
		reach.Text = service.CanBeReached ? "" : "Another program uses the port of Octa Network. This computer can still connect to others.";
		reach.Visibility = service.CanBeReached ? Visibility.Collapsed : Visibility.Visible;
		var rows = service.Computers();
		var found = service.Strangers();
		symbol.Text = whom != null ? "Octa Network: rendering for " + (whom.Length > 30 ? whom.Substring(0, 30) : whom) : "Octa Network: " + rows.Count(r => r.Connected) + " of " + rows.Count + " computers";
		if (!IsVisible && !force)
			return;
		// Only what has changed is built again, so a button does not vanish under the mouse.
		var now = string.Join("\n", rows.Select(r => r.Id + r.Name + r.State + r.Detail + r.Enabled + r.Connected)) + "\n\n" + string.Join("\n", found.Select(f => f.Id + f.Name + f.Address));
		if (now == shown)
			return;
		shown = now;
		computers.Children.Clear();
		if (rows.Count == 0)
			computers.Children.Add(Line("None yet. Once one is added, Cinema 4D and KOMPAS-3D use it automatically.", 13, Quiet));
		foreach (var r in rows)
			computers.Children.Add(Computer(r));
		strangers.Children.Clear();
		foreach (var f in found)
		{
			var one = f;
			var row = new DockPanel();
			var connect = Press("Connect", () => AskCode(one.Address + ":" + one.Port, one.Name));
			DockPanel.SetDock(connect, Dock.Right);
			row.Children.Add(connect);
			var text = new StackPanel();
			text.Children.Add(Line(f.Name, 15, Paper));
			text.Children.Add(Line(f.Way == "nearby" ? "in this network, " + f.Address : "through " + f.Way + ", " + f.Address, 13, Quiet));
			row.Children.Add(text);
			strangers.Children.Add(Box(row));
		}
	}

	string removing;        // the computer that waits for a second click

	UIElement Computer(Service.Row r)
	{
		if (removing == r.Id)
		{
			var ask = new StackPanel();
			ask.Children.Add(Line("Remove " + r.Name + "? This computer goes from the list there as well. To render together again you need a new code.", 14, Paper));
			var answers = Across(Press("Remove", () =>
			{
				removing = null;
				service.Unpair(r.Id);
				Refresh(true);
			}, true), Press("Keep", () =>
			{
				removing = null;
				shown = "";
				Refresh(true);
			}));
			((FrameworkElement)answers.Children[1]).Margin = new Thickness(8, 0, 0, 0);
			answers.Margin = new Thickness(0, 10, 0, 2);
			ask.Children.Add(answers);
			return Box(ask);
		}
		var row = new DockPanel();
		var buttons = Across(Press(r.Enabled ? "Switch off" : "Switch on", () =>
		{
			service.Enable(r.Id, !r.Enabled);
			Refresh(true);
		}), Press("Remove", () =>
		{
			removing = r.Id;
			shown = "";
			Refresh(true);
		}));
		((FrameworkElement)buttons.Children[1]).Margin = new Thickness(8, 0, 0, 0);
		DockPanel.SetDock(buttons, Dock.Right);
		row.Children.Add(buttons);
		var dot = new Ellipse { Width = 9, Height = 9, Margin = new Thickness(0, 7, 10, 0), VerticalAlignment = VerticalAlignment.Top, Fill = !r.Connected ? Edge : r.Renders ? Hot : Paper };
		DockPanel.SetDock(dot, Dock.Left);
		row.Children.Add(dot);
		var text = new StackPanel();
		text.Children.Add(Line(r.Name, 15, r.Connected && r.Enabled ? Paper : Quiet));
		text.Children.Add(Line(r.State, 13, r.SameVersion ? Quiet : Hot));
		if (!string.IsNullOrEmpty(r.Detail))
			text.Children.Add(Line(r.Detail, 13, Quiet));
		row.Children.Add(text);
		return Box(row);
	}
}

} // namespace Octa
