// Octa Network: lets computers render together. See Service.cs for how it works.
//
//   OctaNetwork.exe [/tray|/quit] [/folder=PATH] [/port=N] [/console]
//
// /tray: start without the window. /quit: end the one that runs. /console: no window at all, commands come through the standard input, for tests.
using System;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Threading;
using System.Windows;

[assembly: AssemblyTitle("Octa Network")]
[assembly: AssemblyProduct("Octa")]
[assembly: AssemblyVersion(Octa.Product.Version + ".0")]
[assembly: AssemblyFileVersion(Octa.Product.Version + ".0")]

namespace Octa
{

static class Program
{
	const string Show = "Octa Network shows its window", Quit = "Octa Network ends";

	[STAThread]
	static int Main(string[] args)
	{
		Func<string, string> option = name => args.Where(a => a.StartsWith("/" + name + "=", StringComparison.OrdinalIgnoreCase)).Select(a => a.Substring(name.Length + 2)).FirstOrDefault();
		Func<string, bool> flag = name => args.Any(a => a.Equals("/" + name, StringComparison.OrdinalIgnoreCase));
		var programs = Path.GetDirectoryName(Assembly.GetExecutingAssembly().Location);
		var folder = option("folder") ?? Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Octa", "network");
		int port = option("port") == null ? Link.Port : int.Parse(option("port"));
		if (flag("console"))
			return Console(new Service(folder, option("programs") ?? programs, Product.Version, port));

		// One for every user. A second start brings the window of the first to the front.
		bool first;
		using (var one = new Mutex(true, "Local\\OctaNetwork", out first))
		using (var show = new EventWaitHandle(false, EventResetMode.AutoReset, "Local\\" + Show))
		using (var end = new EventWaitHandle(false, EventResetMode.AutoReset, "Local\\" + Quit))
		{
			if (flag("quit"))
			{
				if (first)
					return 0;
				end.Set();
				try
				{
					one.WaitOne(12000);         // until the other has let go of it
				}
				catch (AbandonedMutexException) { }
				return 0;
			}
			if (!first)
			{
				if (!flag("tray"))
					show.Set();
				return 0;
			}
			Service service;
			try
			{
				service = new Service(folder, programs, Product.Version, port);
				service.Start();
			}
			catch (Exception e)
			{
				MessageBox.Show("Octa Network cannot start: " + e.Message, "Octa Network");
				return 1;
			}
			var app = new Application { ShutdownMode = ShutdownMode.OnExplicitShutdown };
			var window = new MainWindow(service, () => app.Shutdown());
			var listener = new Thread(() =>
			{
				while (show.WaitOne())
					app.Dispatcher.BeginInvoke(new Action(window.Appear));
			}) { IsBackground = true };
			listener.Start();
			new Thread(() =>
			{
				end.WaitOne();
				app.Dispatcher.BeginInvoke(new Action(() => window.Leave()));
			}) { IsBackground = true }.Start();
			if (!flag("tray"))
				window.Appear();
			app.Run();
			service.Stop();
			one.ReleaseMutex();
		}
		return 0;
	}

	static int Console(Service service)
	{
		service.Start();
		System.Console.WriteLine("started " + service.Settings.Id);
		for (string line; (line = System.Console.ReadLine()) != null;)
		{
			var words = line.Split(' ');
			switch (words[0])
			{
				case "code": System.Console.WriteLine("code " + service.NewCode()); break;
				case "pair": System.Console.WriteLine("pair " + (service.Pair(words[1], words[2]) ?? "done")); break;
				case "list":
					foreach (var row in service.Computers())
						System.Console.WriteLine("computer " + row.Name + "|" + row.Connected + "|" + row.Samples + "|" + row.State);
					foreach (var f in service.Strangers())
						System.Console.WriteLine("found " + f.Name + "|" + f.Address + ":" + f.Port + "|" + f.Way);
					System.Console.WriteLine("helps " + (service.HelpsWhom ?? "nobody") + "|" + service.HelpedSamples + "|" + (service.Reason ?? "may") + "|" + service.Traffic);
					System.Console.WriteLine("end");
					break;
				case "share": service.Settings.Share = words[1] == "1"; service.Settings.Save(); System.Console.WriteLine("ok"); break;
				case "power": service.Settings.Power = int.Parse(words[1]); System.Console.WriteLine("ok"); break;
				case "name": service.Settings.Name = words[1]; System.Console.WriteLine("ok"); break;
				case "enable": service.Enable(service.Settings.Peers[int.Parse(words[1])].Id, words[2] == "1"); System.Console.WriteLine("ok"); break;
				case "remove": service.Unpair(service.Settings.Peers[int.Parse(words[1])].Id); System.Console.WriteLine("ok"); break;
				case "quit": service.Stop(); return 0;
			}
		}
		service.Stop();
		return 0;
	}
}

} // namespace Octa
