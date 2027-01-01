// The network part of Octa Network, without any window.
//
// Every computer runs the same program. Engines inside Cinema 4D and KOMPAS-3D connect to the one of their own computer
// and give it their scene, as a list of files named by their content. It offers the list to all computers it is paired
// with. They ask for the files they miss, render with octa_worker.exe and send back pictures, which the engine adds to
// its own. Computers only talk after they were paired with a code, over TLS with the certificates exchanged then.
using System;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Net;
using System.Net.NetworkInformation;
using System.Net.Security;
using System.Net.Sockets;
using System.Runtime.InteropServices;
using System.Security.Authentication;
using System.Security.Cryptography;
using System.Security.Cryptography.X509Certificates;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading;
using System.Threading.Tasks;
using System.Web.Script.Serialization;

namespace Octa
{

// ---- What is remembered ------------------------------------------------------------------------

public class Peer
{
	public string Id, Name, Certificate;        // SHA-256 of the certificate
	public List<string> Addresses = new List<string>();
	public bool Enabled = true;                 // help each other
	// The other one does not know this computer any more, for example because it was removed there.
	[ScriptIgnore] public bool Forgotten;
	[ScriptIgnore] public DateTime AskAgain;
	[ScriptIgnore] public int Rejected;         // times in a row
}

public class Settings
{
	public string Id, Name, Identity;           // Identity: the certificate with its key, readable for this user only
	public bool Share = true, OnlyIdle;
	public int Power = 100, FromHour, ToHour;   // equal hours: always
	public List<Peer> Peers = new List<Peer>();

	static string file;
	static readonly JavaScriptSerializer Json = new JavaScriptSerializer();

	public static Settings Load(string folder)
	{
		file = Path.Combine(folder, "settings.json");
		Settings s = null;
		try
		{
			s = Json.Deserialize<Settings>(File.ReadAllText(file));
		}
		catch (Exception) { }       // none yet, or damaged
		if (s == null)
			s = new Settings();
		if (string.IsNullOrEmpty(s.Id))
			s.Id = Guid.NewGuid().ToString("N");
		if (string.IsNullOrEmpty(s.Name))
			s.Name = Environment.MachineName;
		return s;
	}

	public void Save()
	{
		lock (this)
			// Scanners of viruses like to look at files that have just been written, and another thread may add an address.
			for (int i = 0; i < 20; ++i)
				try
				{
					var fresh = file + ".new";
					File.WriteAllText(fresh, Json.Serialize(this));
					if (File.Exists(file))
						File.Replace(fresh, file, null);
					else
						File.Move(fresh, file);
					return;
				}
				catch (Exception e)
				{
					if (i == 19)
						Log.Write("the settings cannot be saved: " + e.Message);
					Thread.Sleep(25);
				}
	}

	// A certificate of this computer, made once.
	public X509Certificate2 Certificate()
	{
		if (!string.IsNullOrEmpty(Identity))
			try
			{
				var bytes = ProtectedData.Unprotect(Convert.FromBase64String(Identity), null, DataProtectionScope.CurrentUser);
				return new X509Certificate2(bytes, "", X509KeyStorageFlags.UserKeySet | X509KeyStorageFlags.Exportable);
			}
			catch (CryptographicException) { }      // the settings of another user or computer: all pairs are void
		using (var key = new RSACng(3072))
		{
			var request = new CertificateRequest("CN=Octa Network", key, HashAlgorithmName.SHA256, RSASignaturePadding.Pkcs1);
			using (var made = request.CreateSelfSigned(DateTimeOffset.UtcNow.AddDays(-2), DateTimeOffset.UtcNow.AddYears(50)))
			{
				var bytes = made.Export(X509ContentType.Pkcs12, "");
				Identity = Convert.ToBase64String(ProtectedData.Protect(bytes, null, DataProtectionScope.CurrentUser));
				Peers.Clear();
				Save();
				return new X509Certificate2(bytes, "", X509KeyStorageFlags.UserKeySet | X509KeyStorageFlags.Exportable);
			}
		}
	}
}

// ---- One connection ----------------------------------------------------------------------------

public class Message
{
	public string[] Head;       // words of the first line
	public string Text;         // the lines after it
	public byte[] Body;
}

// Messages over TLS: a length, a few words of text and bytes. Small ones overtake files.
public class Link
{
	public const int Protocol = 1, Port = 47377;
	const int LongestHead = 1 << 20;
	const long LongestBody = 3L << 30;

	readonly TcpClient client;
	readonly SslStream stream;
	readonly object gate = new object();
	readonly LinkedList<Tuple<byte[], Func<byte[]>, string>> urgent = new LinkedList<Tuple<byte[], Func<byte[]>, string>>(), files = new LinkedList<Tuple<byte[], Func<byte[]>, string>>();
	bool closed;

	public readonly bool Outgoing;
	public readonly string Address, Remote;     // where to, and the certificate there
	public string Id, Name, Version;
	public volatile bool Trusted;
	public DateTime Since = DateTime.MaxValue;  // trusted
	public int Ignored;
	public DateTime Heard = DateTime.UtcNow;
	// What the other side told about itself.
	public string Gpu = "", Doing = "";
	public bool Shares;
	public long Sent, Received;

	Link(TcpClient client, SslStream stream, bool outgoing)
	{
		this.client = client;
		this.stream = stream;
		Outgoing = outgoing;
		Address = ((IPEndPoint)client.Client.RemoteEndPoint).Address.MapToIPv4().ToString();
		Remote = Print(stream.RemoteCertificate);
	}

	public static string Print(X509Certificate certificate)
	{
		using (var sha = SHA256.Create())
			return BitConverter.ToString(sha.ComputeHash(certificate.GetRawCertData())).Replace("-", "").ToLowerInvariant();
	}

	// Any certificate is accepted here: who it belongs to is checked by its fingerprint afterwards.
	public static Link Connect(string address, int port, X509Certificate2 own, int timeout)
	{
		var client = new TcpClient(AddressFamily.InterNetwork) { NoDelay = true };
		try
		{
			var pending = client.BeginConnect(address, port, null, null);
			if (!pending.AsyncWaitHandle.WaitOne(timeout))
				throw new TimeoutException();
			client.EndConnect(pending);
			Prepare(client);
			var stream = new SslStream(client.GetStream(), false, (s, c, chain, errors) => c != null, (s, host, local, remote, issuers) => own);
			stream.AuthenticateAsClient("octa", new X509CertificateCollection { own }, SslProtocols.Tls12, false);
			return Finish(client, stream, true);
		}
		catch
		{
			client.Close();
			throw;
		}
	}

	public static Link Accept(TcpClient client, X509Certificate2 own)
	{
		try
		{
			Prepare(client);
			var stream = new SslStream(client.GetStream(), false, (s, c, chain, errors) => c != null);
			stream.AuthenticateAsServer(own, true, SslProtocols.Tls12, false);
			return Finish(client, stream, false);
		}
		catch
		{
			client.Close();
			throw;
		}
	}

	static void Prepare(TcpClient client)
	{
		client.NoDelay = true;
		client.ReceiveTimeout = client.SendTimeout = 15000;
		client.Client.SetSocketOption(SocketOptionLevel.Socket, SocketOptionName.KeepAlive, true);
	}

	static Link Finish(TcpClient client, SslStream stream, bool outgoing)
	{
		if (!stream.IsMutuallyAuthenticated || !stream.IsEncrypted || stream.RemoteCertificate == null)
			throw new AuthenticationException();
		client.ReceiveTimeout = 45000;      // pings come every ten seconds
		client.SendTimeout = 120000;
		return new Link(client, stream, outgoing);
	}

	public void Send(string head, string text = "", byte[] body = null)
	{
		Queue(urgent, head, text, body == null ? (Func<byte[]>)null : () => body, null);
	}

	// name: a later one of the same name takes the place of one that still waits.
	public void SendLatest(string name, string head, Func<byte[]> body)
	{
		Queue(files, head, "", body, name);
	}

	void Queue(LinkedList<Tuple<byte[], Func<byte[]>, string>> queue, string head, string text, Func<byte[]> body, string name)
	{
		var bytes = Encoding.UTF8.GetBytes(head + "\n" + text);
		lock (gate)
		{
			if (closed)
				return;
			if (name != null)
				for (var n = queue.First; n != null; n = n.Next)
					if (n.Value.Item3 == name)
					{
						n.Value = Tuple.Create(bytes, body, name);
						return;
					}
			queue.AddLast(Tuple.Create(bytes, body, name));
			Monitor.Pulse(gate);
		}
	}

	public void Forget(Func<string, bool> which)
	{
		lock (gate)
			for (var n = files.First; n != null;)
			{
				var next = n.Next;
				if (n.Value.Item3 != null && which(n.Value.Item3))
					files.Remove(n);
				n = next;
			}
	}

	public void Start(Action<Link, Message> received, Action<Link> ended)
	{
		new Thread(() => Write()) { IsBackground = true, Name = "send to " + Address }.Start();
		new Thread(() =>
		{
			try
			{
				for (;;)
				{
					var m = Read();
					Heard = DateTime.UtcNow;
					received(this, m);
				}
			}
			catch (Exception e)
			{
				if (!(e is IOException || e is ObjectDisposedException || e is SocketException))
					Log.Write("connection to " + (Name ?? Address) + ": " + e.Message);
			}
			Close();
			ended(this);
		}) { IsBackground = true, Name = "listen to " + Address }.Start();
	}

	void Write()
	{
		try
		{
			for (;;)
			{
				Tuple<byte[], Func<byte[]>, string> next;
				lock (gate)
				{
					while (!closed && urgent.Count == 0 && files.Count == 0)
						Monitor.Wait(gate);
					if (closed)
						return;
					var queue = urgent.Count > 0 ? urgent : files;
					next = queue.First.Value;
					queue.RemoveFirst();
				}
				var body = next.Item2 == null ? new byte[0] : next.Item2();
				if (body == null)
					continue;       // out of date meanwhile
				var sizes = new byte[12];
				BitConverter.GetBytes(next.Item1.Length).CopyTo(sizes, 0);
				BitConverter.GetBytes((long)body.Length).CopyTo(sizes, 4);
				stream.Write(sizes, 0, sizes.Length);
				stream.Write(next.Item1, 0, next.Item1.Length);
				for (int done = 0; done < body.Length;)
				{
					int part = Math.Min(body.Length - done, 1 << 18);
					stream.Write(body, done, part);
					done += part;
				}
				stream.Flush();
				Sent += 12 + next.Item1.Length + body.Length;
			}
		}
		catch (Exception) { }
		Close();
	}

	Message Read()
	{
		var sizes = Exactly(12);
		int head = BitConverter.ToInt32(sizes, 0);
		long body = BitConverter.ToInt64(sizes, 4);
		// Strangers have nothing to send but a few words.
		if (head < 1 || head > LongestHead * (Trusted ? 64 : 1) || body < 0 || body > (Trusted ? Math.Min(LongestBody, int.MaxValue - 64) : 0))
			throw new InvalidDataException("unexpected size");
		var text = Encoding.UTF8.GetString(Exactly(head));
		int end = text.IndexOf('\n');
		if (end < 0)
			end = text.Length;
		var message = new Message { Head = text.Substring(0, end).Split(' '), Text = end < text.Length ? text.Substring(end + 1) : "", Body = Exactly((int)body) };
		Received += 12 + head + body;
		return message;
	}

	byte[] Exactly(int count)
	{
		var bytes = new byte[count];
		for (int done = 0; done < count;)
		{
			int got = stream.Read(bytes, done, Math.Min(count - done, 1 << 20));
			if (got <= 0)
				throw new EndOfStreamException();
			done += got;
		}
		return bytes;
	}

	public void Close()
	{
		lock (gate)
		{
			if (closed)
				return;
			closed = true;
			Monitor.PulseAll(gate);
		}
		client.Close();
	}

	public bool Closed { get { lock (gate) return closed; } }
}

// ---- Files named by their content ----------------------------------------------------------------

public class Store
{
	static readonly Regex Name = new Regex("^[0-9a-f]{64}$");
	readonly string folder;

	public Store(string folder)
	{
		this.folder = folder;
		Directory.CreateDirectory(folder);
	}

	public string Folder { get { return folder; } }
	public static bool IsHash(string text) { return Name.IsMatch(text); }
	public bool Has(string hash) { return File.Exists(Path.Combine(folder, hash)); }

	public static string HashOf(byte[] bytes)
	{
		using (var sha = new SHA256Cng())
			return BitConverter.ToString(sha.ComputeHash(bytes)).Replace("-", "").ToLowerInvariant();
	}

	public void Put(string hash, byte[] bytes)
	{
		if (!IsHash(hash) || HashOf(bytes) != hash)
			throw new InvalidDataException("a file is damaged");
		var path = Path.Combine(folder, hash);
		if (File.Exists(path))
			return;
		var fresh = path + "." + Guid.NewGuid().ToString("N").Substring(0, 8);
		File.WriteAllBytes(fresh, bytes);
		try
		{
			File.Move(fresh, path);
		}
		catch (IOException)
		{
			File.Delete(fresh);     // it came twice
		}
	}

	public byte[] Get(string hash) { return File.ReadAllBytes(Path.Combine(folder, hash)); }

	// Nothing stays for ever: what was not used for days goes, and the oldest when it gets too much.
	public void Clean(int days, long most)
	{
		long sum = 0;
		foreach (var file in new DirectoryInfo(folder).GetFiles().OrderByDescending(f => f.LastWriteTimeUtc))
		{
			sum += file.Length;
			if (file.LastWriteTimeUtc < DateTime.UtcNow.AddDays(-days) || sum > most && file.LastWriteTimeUtc < DateTime.UtcNow.AddHours(-3))
				try
				{
					file.Delete();
				}
				catch (IOException) { }
				catch (UnauthorizedAccessException) { }
		}
	}
}

// Scenes and pictures on their way. Lists of numbers get much smaller when every number is replaced by the difference to an
// earlier one and the first, second, third and fourth bytes of all of them are put together. Which distance suits is tried out
// for every block.
static class Pack
{
	const int Block = 4 << 20, Probe = 1 << 16;
	static readonly int[] Distances = { -1, 0, 1, 2, 3 };       // in numbers of four bytes; -1: leave the bytes as they are
	static readonly ParallelOptions Some = new ParallelOptions { MaxDegreeOfParallelism = Math.Max(1, Environment.ProcessorCount / 3) };

	public static byte[] Packed(byte[] bytes)
	{
		var blocks = new byte[(bytes.Length + Block - 1) / Block][];
		Parallel.For(0, blocks.Length, Some, i => blocks[i] = PackBlock(bytes, i * Block, Math.Min(Block, bytes.Length - i * Block)));
		using (var to = new MemoryStream(8 + blocks.Sum(b => b.Length + 4)))
		{
			to.Write(BitConverter.GetBytes((long)bytes.Length), 0, 8);
			foreach (var b in blocks)
			{
				to.Write(BitConverter.GetBytes(b.Length), 0, 4);
				to.Write(b, 0, b.Length);
			}
			return to.ToArray();
		}
	}

	public static byte[] Unpacked(byte[] packed, long most)
	{
		if (packed.Length < 8)
			throw new InvalidDataException("a file is damaged");
		long size = BitConverter.ToInt64(packed, 0);
		if (size < 0 || size > Math.Min(most, int.MaxValue - 64))
			throw new InvalidDataException("a file is larger than it should be");
		var starts = new List<int>();
		int at = 8;
		for (long done = 0; done < size; done += Block)
		{
			int length = at + 4 <= packed.Length ? BitConverter.ToInt32(packed, at) : 0;
			if (length < 1 || length > packed.Length - at - 4)
				throw new InvalidDataException("a file is damaged");
			starts.Add(at);
			at += 4 + length;
		}
		var bytes = new byte[size];
		try
		{
			Parallel.For(0, starts.Count, Some, i => UnpackBlock(packed, starts[i] + 4, BitConverter.ToInt32(packed, starts[i]), bytes, i * Block, (int)Math.Min(Block, size - (long)i * Block)));
		}
		catch (AggregateException e)
		{
			throw new InvalidDataException(e.InnerException.Message);
		}
		return bytes;
	}

	static byte[] PackBlock(byte[] bytes, int start, int length)
	{
		int probe = Math.Min(length, Probe), from = start + (length - probe) / 2 / 4 * 4, best = -1;
		long least = long.MaxValue;
		foreach (int distance in Distances)
		{
			long size = Deflate(Arranged(bytes, from, probe, distance), distance).Length;
			if (size < least)
			{
				least = size;
				best = distance;
			}
		}
		var packed = Deflate(Arranged(bytes, start, length, best), best);
		if (packed.Length < length)
			return packed;
		var plain = new byte[length + 1];
		plain[0] = 255;
		Buffer.BlockCopy(bytes, start, plain, 1, length);
		return plain;
	}

	static byte[] Deflate(byte[] bytes, int distance)
	{
		using (var to = new MemoryStream(bytes.Length / 2 + 64))
		{
			to.WriteByte((byte)(distance + 1));
			using (var pack = new DeflateStream(to, CompressionLevel.Fastest, true))
				pack.Write(bytes, 0, bytes.Length);
			return to.ToArray();
		}
	}

	static byte[] Arranged(byte[] bytes, int start, int length, int distance)
	{
		var result = new byte[length];
		if (distance < 0)
		{
			Buffer.BlockCopy(bytes, start, result, 0, length);
			return result;
		}
		int count = length / 4;
		var numbers = new uint[count];
		Buffer.BlockCopy(bytes, start, numbers, 0, count * 4);
		for (int i = 0; i < count; ++i)
		{
			uint n = unchecked(numbers[i] - (distance > 0 && i >= distance ? numbers[i - distance] : 0));
			result[i] = (byte)n;
			result[count + i] = (byte)(n >> 8);
			result[count * 2 + i] = (byte)(n >> 16);
			result[count * 3 + i] = (byte)(n >> 24);
		}
		Buffer.BlockCopy(bytes, start + count * 4, result, count * 4, length - count * 4);
		return result;
	}

	static void UnpackBlock(byte[] packed, int at, int size, byte[] bytes, int start, int length)
	{
		int kind = packed[at];
		if (kind == 255)
		{
			if (size != length + 1)
				throw new InvalidDataException("a file is damaged");
			Buffer.BlockCopy(packed, at + 1, bytes, start, length);
			return;
		}
		if (kind > Distances.Length - 1)
			throw new InvalidDataException("a file is damaged");
		var arranged = new byte[length];
		using (var from = new DeflateStream(new MemoryStream(packed, at + 1, size - 1), CompressionMode.Decompress))
		{
			int done = 0;
			for (int got; done < length && (got = from.Read(arranged, done, length - done)) > 0;)
				done += got;
			if (done < length || from.ReadByte() >= 0)
				throw new InvalidDataException("a file is damaged");
		}
		int distance = kind - 1;
		if (distance < 0)
		{
			Buffer.BlockCopy(arranged, 0, bytes, start, length);
			return;
		}
		int count = length / 4;
		var numbers = new uint[count];
		for (int i = 0; i < count; ++i)
		{
			uint n = arranged[i] | (uint)arranged[count + i] << 8 | (uint)arranged[count * 2 + i] << 16 | (uint)arranged[count * 3 + i] << 24;
			numbers[i] = unchecked(n + (distance > 0 && i >= distance ? numbers[i - distance] : 0));
		}
		Buffer.BlockCopy(numbers, 0, bytes, start, count * 4);
		Buffer.BlockCopy(arranged, count * 4, bytes, start + count * 4, length - count * 4);
	}
}

static class Log
{
	static readonly object Gate = new object();
	static string file;

	public static void Open(string folder)
	{
		file = Path.Combine(folder, "network.log");
		if (File.Exists(file) && new FileInfo(file).Length > 2 << 20)
			File.Delete(file);
	}

	public static void Write(string text)
	{
		lock (Gate)
			try
			{
				if (file != null)
					File.AppendAllText(file, DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss  ", CultureInfo.InvariantCulture) + text + Environment.NewLine);
			}
			catch (IOException) { }
	}
}

// ---- Codes --------------------------------------------------------------------------------------

// Two computers show that they know the same code without sending it. What they compare contains both certificates, so
// nobody can sit in between.
public static class Code
{
	public const string Letters = "ABCDEFGHJKMNPQRSTUVWXYZ23456789";

	public static string Fresh()
	{
		var text = new StringBuilder();
		using (var random = RandomNumberGenerator.Create())
		{
			var one = new byte[1];
			while (text.Length < 9)
			{
				if (text.Length == 4)
				{
					text.Append('-');
					continue;
				}
				random.GetBytes(one);
				if (one[0] < 256 / Letters.Length * Letters.Length)
					text.Append(Letters[one[0] % Letters.Length]);
			}
		}
		return text.ToString();
	}

	// typing, showing: the certificates of the computer where the code is typed and of the one that shows it.
	public static string Proof(string code, string role, string typing, string showing)
	{
		var plain = new string(code.ToUpperInvariant().Where(c => Letters.IndexOf(c) >= 0).ToArray());
		using (var slow = new Rfc2898DeriveBytes(Encoding.ASCII.GetBytes(plain), Encoding.ASCII.GetBytes("octa-pair:" + typing + showing), 300000, HashAlgorithmName.SHA256))
		using (var mac = new HMACSHA256(slow.GetBytes(32)))
			return BitConverter.ToString(mac.ComputeHash(Encoding.ASCII.GetBytes(role + typing + showing))).Replace("-", "");
	}

	public static bool Same(string a, string b)
	{
		int different = a.Length ^ b.Length;
		for (int i = 0; i < Math.Min(a.Length, b.Length); ++i)
			different |= a[i] ^ b[i];
		return different == 0;
	}
}

// ---- Rendering for others -------------------------------------------------------------------------

// A scene that another computer wants help with.
class Help
{
	public string Job, List;
	public Link From;
	public long Revision;
	public HashSet<string> Missing = new HashSet<string>();
	public bool Busy = true;            // somebody looks at it
	public DateTime Since = DateTime.UtcNow;
	public int Failures;
}

class Worker
{
	readonly Service service;
	readonly object gate = new object();
	readonly List<Help> jobs = new List<Help>();
	Process process;
	Help current;
	long running;               // revision that the process has
	string lists, films;
	int power = -1, crashes;
	bool resting;
	DateTime crashed;
	public string Gpu = "";
	public long Samples;

	public Worker(Service service)
	{
		this.service = service;
		lists = Path.Combine(service.Folder, "lists");
		films = Path.Combine(service.Folder, "films");
		Directory.CreateDirectory(lists);
		Directory.CreateDirectory(films);
	}

	public string HelpsWhom { get { lock (gate) return current != null && !resting ? current.From.Name : null; } }

	// A new scene, or the next state of one.
	public void Offer(Link from, string job, long revision, string list)
	{
		var wanted = new HashSet<string>();
		foreach (var line in list.Split('\n').Skip(1))
		{
			var words = line.Split(' ');
			if (words.Length == 3)
			{
				if (!Store.IsHash(words[1]))
					throw new InvalidDataException("the list of a scene is damaged");
				wanted.Add(words[1]);
			}
		}
		wanted.RemoveWhere(service.Received.Has);
		lock (gate)
		{
			var help = jobs.FirstOrDefault(j => j.Job == job && j.From == from);
			if (help == null)
				jobs.Add(help = new Help { Job = job, From = from });
			help.Revision = revision;
			help.List = list;
			help.Missing = wanted;
			help.Failures = 0;
			help.Busy = true;
		}
		if (wanted.Count > 0)
		{
			from.Send("need " + job + " " + revision, string.Join("\n", wanted));
			from.Send("state " + job + " 1 0");
		}
		Arrange();
	}

	public void Arrived(string hash)
	{
		lock (gate)
			foreach (var job in jobs)
				job.Missing.Remove(hash);
		Arrange();
	}

	public void Busy(Link from, string job, bool busy)
	{
		lock (gate)
			foreach (var j in jobs)
				if (j.Job == job && j.From == from)
					j.Busy = busy;
		Arrange();
	}

	public void Drop(Link from, string job)
	{
		lock (gate)
			jobs.RemoveAll(j => j.From == from && (job == null || j.Job == job));
		Arrange();
	}

	// Gives the process what it should do now. Also called every second.
	public void Arrange()
	{
		lock (gate)
		{
			bool may = service.MayHelp;
			// First come, first served, as long as somebody waits for the picture.
			var next = jobs.FirstOrDefault(j => j.Busy && j.Missing.Count == 0 && j.Failures < 3 && !j.From.Closed);
			if (next == null || !may)
			{
				if (process != null && !resting)
				{
					resting = true;
					Tell("pause");
				}
				foreach (var j in jobs)
					if (j.Missing.Count == 0)
						j.From.Send("state " + j.Job + " " + (j.Failures < 3 ? 0 : 3) + " " + (j == current ? Samples : 0));
				// The memory of the card belongs to the user again after a while.
				if (process != null && resting && (jobs.Count == 0 || !may) && DateTime.UtcNow - rested > TimeSpan.FromMinutes(2))
					Stop();
				if (!resting)
					rested = DateTime.UtcNow;
				return;
			}
			rested = DateTime.UtcNow;
			if (process == null)
			{
				if (crashes > 3 && DateTime.UtcNow - crashed < TimeSpan.FromMinutes(5) || !Start())
					return;
				current = null;
			}
			if (power != service.Settings.Power)
				Tell("power " + (power = service.Settings.Power));
			if (current != next || running != next.Revision)
			{
				current = next;
				running = next.Revision;
				Samples = 0;
				var file = Path.Combine(lists, next.Job + "-" + next.Revision + ".txt");
				File.WriteAllText(file, next.List);
				Tell("scene " + next.Revision + " " + file);
			}
			if (resting)
			{
				resting = false;
				Tell("resume");
				next.From.Send("state " + next.Job + " " + (Samples > 0 ? 2 : 1) + " " + Samples);
			}
		}
	}
	DateTime rested = DateTime.UtcNow;

	bool Start()
	{
		var program = Path.Combine(service.Programs, "octa_worker.exe");
		if (!File.Exists(program))
			return false;
		// A number of its own for the random samples, the same all the time.
		int seed = Math.Abs(BitConverter.ToInt32(SHA256.Create().ComputeHash(Encoding.ASCII.GetBytes(service.Settings.Id)), 0) % 1000000000) + 1000;
		var info = new ProcessStartInfo(program, "\"" + service.Received.Folder + "\" \"" + films + "\" " + seed + " \"" + Path.Combine(service.Folder, "worker.cache") + "\"")
		{
			UseShellExecute = false, CreateNoWindow = true, RedirectStandardInput = true, RedirectStandardOutput = true, StandardOutputEncoding = Encoding.UTF8
		};
		var p = new Process { StartInfo = info, EnableRaisingEvents = true };
		try
		{
			p.Start();
		}
		catch (System.ComponentModel.Win32Exception e)
		{
			Log.Write("the worker does not start: " + e.Message);
			return false;
		}
		Jail.Add(p);
		process = p;
		power = -1;
		running = -1;
		resting = false;
		new Thread(() =>
		{
			for (string line; (line = p.StandardOutput.ReadLine()) != null;)
				try
				{
					Said(p, line);
				}
				catch (Exception e)
				{
					Log.Write("worker: " + e.Message);
				}
			p.WaitForExit();
			lock (gate)
				if (process == p)
				{
					process = null;
					if (current != null)
						++current.Failures;
					++crashes;
					crashed = DateTime.UtcNow;
					Log.Write("the worker ended unexpectedly, code " + p.ExitCode);
				}
			p.Dispose();
		}) { IsBackground = true, Name = "worker" }.Start();
		return true;
	}

	void Tell(string line)
	{
		try
		{
			var bytes = Encoding.UTF8.GetBytes(line + "\n");
			process.StandardInput.BaseStream.Write(bytes, 0, bytes.Length);
			process.StandardInput.BaseStream.Flush();
		}
		catch (Exception) { }       // its end is noticed by the one who listens
	}

	public void Stop()
	{
		lock (gate)
		{
			if (process == null)
				return;
			var p = process;
			process = null;
			current = null;
			resting = false;
			try
			{
				p.StandardInput.Close();
				if (!p.WaitForExit(3000))
					p.Kill();
			}
			catch (Exception) { }
		}
	}

	void Said(Process from, string line)
	{
		var words = line.Split(new[] { ' ' }, 2);
		var rest = words.Length > 1 ? words[1] : "";
		Help job;
		long revision;
		lock (gate)
		{
			if (process != from)
				return;
			job = current;
			revision = running;
		}
		switch (words[0])
		{
			case "ready":
				Gpu = rest;
				service.TellAll();
				break;
			case "log":
			case "error":
				Log.Write("worker: " + rest);
				break;
			case "state":
				if (job != null)
				{
					if (rest == "3")
						lock (gate)
							job.Failures = 3;
					job.From.Send("state " + job.Job + " " + rest + " " + Samples);
				}
				break;
			case "film":
				{
					var parts = rest.Split(new[] { ' ' }, 3);
					long of = long.Parse(parts[0]), samples = long.Parse(parts[1]);
					var file = parts[2];
					if (job == null || of != revision)
					{
						File.Delete(file);
						break;
					}
					Samples = samples;
					// Only the newest picture travels when the connection is slow.
					job.From.SendLatest("film " + job.Job, "film " + job.Job + " " + of + " " + samples, () =>
					{
						try
						{
							return Pack.Packed(File.ReadAllBytes(file));
						}
						catch (IOException)
						{
							return null;
						}
					});
					job.From.Send("state " + job.Job + " 2 " + samples);
					// Older ones are not needed any more.
					foreach (var old in new DirectoryInfo(films).GetFiles("film-*"))
						if (old.LastWriteTimeUtc < DateTime.UtcNow.AddSeconds(-90))
							try
							{
								old.Delete();
							}
							catch (IOException) { }
					break;
				}
		}
	}
}

// Ends the worker together with this program, whatever happens to it.
static class Jail
{
	[DllImport("kernel32.dll", CharSet = CharSet.Unicode)] static extern IntPtr CreateJobObject(IntPtr security, string name);
	[DllImport("kernel32.dll")] static extern bool SetInformationJobObject(IntPtr job, int type, IntPtr info, uint length);
	[DllImport("kernel32.dll")] static extern bool AssignProcessToJobObject(IntPtr job, IntPtr process);
	static IntPtr job;

	public static void Add(Process process)
	{
		if (job == IntPtr.Zero)
		{
			job = CreateJobObject(IntPtr.Zero, null);
			// JOBOBJECT_EXTENDED_LIMIT_INFORMATION with KILL_ON_JOB_CLOSE, 144 bytes in 64 bits.
			var info = Marshal.AllocHGlobal(144);
			for (int i = 0; i < 144; ++i)
				Marshal.WriteByte(info, i, 0);
			Marshal.WriteInt32(info, 16, 0x2000);
			SetInformationJobObject(job, 9, info, 144);
			Marshal.FreeHGlobal(info);
		}
		AssignProcessToJobObject(job, process.Handle);
	}
}

// ---- Engines on this computer -----------------------------------------------------------------------

// An engine inside Cinema 4D or KOMPAS-3D that asks for help.
class Engine
{
	readonly Service service;
	readonly TcpClient client;
	readonly NetworkStream stream;
	readonly object gate = new object();
	readonly Dictionary<string, string[]> states = new Dictionary<string, string[]>();      // computer -> state, samples, name
	string told = "";
	public readonly string Job = Guid.NewGuid().ToString("N").Substring(0, 12);
	public string Name = "", List;
	public long Revision;
	public bool Busy = true;

	public Engine(Service service, TcpClient client)
	{
		this.service = service;
		this.client = client;
		client.NoDelay = true;
		stream = client.GetStream();
	}

	// Until the engine is gone.
	public void Talk(string token)
	{
		client.ReceiveTimeout = 5000;
		var first = Read().Split('\n');
		if (!Code.Same(first[0], "hello " + token))
			return;
		Name = first.Length > 1 ? first[1] : "";
		client.ReceiveTimeout = 0;
		service.Add(this);
		try
		{
			for (;;)
			{
				var text = Read();
				int end = text.IndexOf('\n');
				var head = (end < 0 ? text : text.Substring(0, end)).Split(' ');
				if (head[0] == "scene")
				{
					lock (gate)
						foreach (var s in states.Values)
							s[1] = "0";
					Revision = long.Parse(head[1]);
					List = text.Substring(end + 1);
					Busy = true;
					service.Offer(this, null);
				}
				else if (head[0] == "busy")
				{
					Busy = head[1] == "1";
					service.TellBusy(this);
				}
			}
		}
		finally
		{
			service.Remove(this);
		}
	}

	string Read()
	{
		var size = Exactly(4);
		int count = BitConverter.ToInt32(size, 0);
		if (count < 0 || count > 256 << 20)
			throw new InvalidDataException();
		return Encoding.UTF8.GetString(Exactly(count));
	}

	byte[] Exactly(int count)
	{
		var bytes = new byte[count];
		for (int done = 0; done < count;)
		{
			int got = stream.Read(bytes, done, count - done);
			if (got <= 0)
				throw new EndOfStreamException();
			done += got;
		}
		return bytes;
	}

	void Write(string text)
	{
		var bytes = Encoding.UTF8.GetBytes(text);
		lock (stream)
		{
			stream.Write(BitConverter.GetBytes(bytes.Length), 0, 4);
			stream.Write(bytes, 0, bytes.Length);
		}
	}

	public void Film(Link from, long revision, string file)
	{
		Write("film " + revision + "\n" + from.Name + " " + from.Id + "\n" + file);
	}

	public void State(Link from, string state, string samples)
	{
		lock (gate)
			states[from.Id] = new[] { state, samples, from.Name };
	}

	public void Gone(Link from)
	{
		lock (gate)
			states.Remove(from.Id);
	}

	public bool IsRendering(string id)
	{
		string[] s;
		lock (gate)
			return states.TryGetValue(id, out s) && (s[0] == "1" || s[0] == "2");
	}

	public long SamplesOf(string id)
	{
		string[] s;
		lock (gate)
			return states.TryGetValue(id, out s) ? long.Parse(s[1]) : 0;
	}

	// The list of helpers, when it has changed.
	public void Tell()
	{
		string text;
		lock (gate)
			text = "nodes\n" + string.Join("\n", states.Values.Select(s => s[0] + " " + s[1] + " " + s[2]));
		if (text == told)
			return;
		told = text;
		Write(text);
	}

	public void Close() { client.Close(); }
}

// ---- All of it together ----------------------------------------------------------------------------

public class Found
{
	public string Id, Name, Address, Way;
	public int Port;
	public DateTime Seen;
}

public class Service
{
	public readonly string Folder, Programs, Version;
	public readonly Settings Settings;
	public readonly Store Own, Received;
	public event Action Changed = delegate { };

	readonly X509Certificate2 certificate;
	readonly string print;
	readonly int port;
	readonly Worker worker;
	readonly object gate = new object();
	readonly List<Link> links = new List<Link>();
	readonly List<Engine> engines = new List<Engine>();
	readonly Dictionary<string, Found> found = new Dictionary<string, Found>();
	readonly HashSet<string> trying = new HashSet<string>();
	readonly string films;
	TcpListener listener, local;
	UdpClient caller;
	volatile bool stopped;
	string code;
	DateTime codeUntil;
	int codeTries;

	public Service(string folder, string programs, string version, int port = Link.Port)
	{
		Folder = folder;
		Programs = programs;
		Version = version;
		this.port = port;
		Directory.CreateDirectory(folder);
		Log.Open(folder);
		AppDomain.CurrentDomain.UnhandledException += (s, e) => Log.Write("ended by an error: " + e.ExceptionObject);
		Settings = Settings.Load(folder);
		certificate = Settings.Certificate();
		print = Link.Print(certificate);
		Settings.Save();
		Own = new Store(Path.Combine(folder, "scenes"));            // written by the engines
		Received = new Store(Path.Combine(folder, "received"));
		films = Path.Combine(folder, "incoming");
		Directory.CreateDirectory(films);
		foreach (var old in Directory.GetFiles(films))
			Try(() => File.Delete(old));
		worker = new Worker(this);
	}

	static void Try(Action action)
	{
		try
		{
			action();
		}
		catch (Exception) { }
	}

	public void Start()
	{
		// For the engines of this computer: only from here, and only with the word in a file of this user.
		local = new TcpListener(IPAddress.Loopback, 0);
		local.Start();
		var token = Guid.NewGuid().ToString("N") + Guid.NewGuid().ToString("N");
		File.WriteAllText(Path.Combine(Folder, "service.txt"), ((IPEndPoint)local.LocalEndpoint).Port + " " + token);
		Loop("engines", () =>
		{
			var client = local.AcceptTcpClient();
			new Thread(() =>
			{
				Try(() => new Engine(this, client).Talk(token));
				client.Close();
			}) { IsBackground = true, Name = "engine" }.Start();
		});

		try
		{
			listener = new TcpListener(IPAddress.Any, port);
			listener.Start();
			Loop("computers", () =>
			{
				var client = listener.AcceptTcpClient();
				new Thread(() => Try(() => Begin(Link.Accept(client, certificate)))) { IsBackground = true, Name = "greeting" }.Start();
			});
		}
		catch (SocketException e)
		{
			Log.Write("others cannot connect to this computer: " + e.Message);
			listener = null;
		}
		try
		{
			caller = new UdpClient(AddressFamily.InterNetwork) { EnableBroadcast = true };
			caller.Client.SetSocketOption(SocketOptionLevel.Socket, SocketOptionName.ReuseAddress, true);
			caller.Client.Bind(new IPEndPoint(IPAddress.Any, Link.Port));
			Loop("calls", Hear);
		}
		catch (SocketException e)
		{
			Log.Write("computers nearby cannot be found: " + e.Message);
			caller = null;
		}
		int second = 0;
		Loop("clock", () =>
		{
			Thread.Sleep(1000);
			++second;
			worker.Arrange();
			Engine[] all;
			lock (gate)
				all = engines.ToArray();
			foreach (var e in all)
				Try(e.Tell);
			if (second % 5 == 1)
			{
				Call();
				Reach();
				Invite();
			}
			if (second % 10 == 0)
			{
				TellAll();
				lock (gate)
					foreach (var key in found.Where(f => f.Value.Seen < DateTime.UtcNow.AddSeconds(-75)).Select(f => f.Key).ToList())
						found.Remove(key);
			}
			if (second % 30 == 2)
				ThreadPool.QueueUserWorkItem(_ => Try(AskTailscale));
			if (second % 3600 == 60)
			{
				Own.Clean(2, 20L << 30);
				Received.Clean(7, 20L << 30);
			}
			Changed();
		});
		Log.Write("Octa Network " + Version + " started as " + Settings.Name);
	}

	void Loop(string name, Action action)
	{
		new Thread(() =>
		{
			while (!stopped)
				try
				{
					action();
				}
				catch (Exception e)
				{
					if (stopped)
						return;
					Log.Write(name + ": " + e.Message);
					Thread.Sleep(500);
				}
		}) { IsBackground = true, Name = name }.Start();
	}

	public void Stop()
	{
		stopped = true;
		Try(() => File.Delete(Path.Combine(Folder, "service.txt")));
		Try(() => local.Stop());
		Try(() => listener.Stop());
		Try(() => caller.Close());
		Link[] all;
		lock (gate)
			all = links.ToArray();
		foreach (var link in all)
			link.Close();
		worker.Stop();
	}

	// ---- Finding each other ----

	void Call()
	{
		if (caller == null)
			return;
		var words = Encoding.UTF8.GetBytes("OCTA 1 " + Settings.Id + " " + port + " " + Settings.Name);
		// Into every network this computer belongs to: one call for all only leaves through one of them.
		foreach (var card in NetworkInterface.GetAllNetworkInterfaces())
		{
			if (card.OperationalStatus != OperationalStatus.Up || card.NetworkInterfaceType == NetworkInterfaceType.Loopback)
				continue;
			foreach (var address in card.GetIPProperties().UnicastAddresses)
			{
				if (address.Address.AddressFamily != AddressFamily.InterNetwork || address.IPv4Mask == null || address.IPv4Mask.Equals(IPAddress.Any) || address.IPv4Mask.Equals(IPAddress.Broadcast))
					continue;
				var bytes = address.Address.GetAddressBytes();
				var mask = address.IPv4Mask.GetAddressBytes();
				for (int i = 0; i < 4; ++i)
					bytes[i] |= (byte)~mask[i];
				Try(() => caller.Send(words, words.Length, new IPEndPoint(new IPAddress(bytes), Link.Port)));
			}
		}
	}

	void Hear()
	{
		var from = new IPEndPoint(IPAddress.Any, 0);
		var text = Encoding.UTF8.GetString(caller.Receive(ref from));
		var words = text.Split(new[] { ' ' }, 5);
		int there;
		bool call = words[0] == "OCTA";
		if (words.Length == 5 && (call || words[0] == "OCTB") && words[1] == "1" && words[2] != Settings.Id && words[2].Length == 32 && int.TryParse(words[3], out there))
		{
			Seen(words[2], words[4], from.Address.ToString(), there, "nearby");
			// A firewall that lets no calls in still lets in the answer to its own.
			if (call)
			{
				var answer = Encoding.UTF8.GetBytes("OCTB 1 " + Settings.Id + " " + port + " " + Settings.Name);
				caller.Send(answer, answer.Length, from);
			}
		}
	}

	void Seen(string id, string name, string address, int there, string way)
	{
		name = new string(name.Where(c => !char.IsControl(c)).Take(40).ToArray());
		lock (gate)
		{
			// The way through the house is the faster one.
			Found old;
			if (found.TryGetValue(id, out old) && old.Way == "nearby" && way != "nearby" && old.Seen > DateTime.UtcNow.AddSeconds(-20))
				return;
			found[id] = new Found { Id = id, Name = name, Address = address, Port = there, Way = way, Seen = DateTime.UtcNow };
			var peer = Settings.Peers.FirstOrDefault(p => p.Id == id);
			if (peer != null)
				Remember(peer, address, there);
		}
	}

	static void Remember(Peer peer, string address, int port)
	{
		var where = address + ":" + port;
		if (peer.Addresses.FirstOrDefault() == where)
			return;
		peer.Addresses.Remove(where);
		peer.Addresses.Insert(0, where);
		if (peer.Addresses.Count > 6)
			peer.Addresses.RemoveAt(6);
	}

	// Computers in the network of Tailscale do not hear calls, but the program of it knows them.
	void AskTailscale()
	{
		var program = new[] { Environment.SpecialFolder.ProgramFiles, Environment.SpecialFolder.ProgramFilesX86 }
			.Select(f => Path.Combine(Environment.GetFolderPath(f), "Tailscale", "tailscale.exe")).FirstOrDefault(File.Exists);
		if (program == null)
			return;
		string text;
		using (var p = Process.Start(new ProcessStartInfo(program, "status --json") { UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true, StandardOutputEncoding = Encoding.UTF8 }))
		{
			text = p.StandardOutput.ReadToEnd();
			p.WaitForExit(5000);
		}
		var status = new JavaScriptSerializer { MaxJsonLength = 1 << 26 }.Deserialize<Dictionary<string, object>>(text);
		object peers;
		if (status == null || !status.TryGetValue("Peer", out peers) || !(peers is Dictionary<string, object>))
			return;
		foreach (var entry in ((Dictionary<string, object>)peers).Values.OfType<Dictionary<string, object>>())
		{
			object online, system, addresses;
			if (!entry.TryGetValue("Online", out online) || !true.Equals(online) || entry.TryGetValue("OS", out system) && !"windows".Equals(system) || !entry.TryGetValue("TailscaleIPs", out addresses))
				continue;
			var address = ((System.Collections.IEnumerable)addresses).OfType<string>().FirstOrDefault(a => a.Contains("."));
			if (address == null)
				continue;
			lock (gate)
				if (links.Any(l => l.Address == address && !l.Closed))
					continue;
			Ask(address, Link.Port, "Tailscale");
		}
	}

	// Connects for a moment to learn who is there.
	void Ask(string address, int there, string way)
	{
		ThreadPool.QueueUserWorkItem(_ => Try(() => Begin(Link.Connect(address, there, certificate, 4000), way)));
	}

	// Connects to the paired computers that are not there.
	void Reach()
	{
		var wanted = new List<Tuple<Peer, string>>();
		lock (gate)
			foreach (var peer in Settings.Peers)
				if (DateTime.UtcNow >= peer.AskAgain && !links.Any(l => l.Id == peer.Id && l.Trusted && !l.Closed) && trying.Add(peer.Id))
					wanted.Add(Tuple.Create(peer, string.Join(",", peer.Addresses)));
		foreach (var entry in wanted)
			ThreadPool.QueueUserWorkItem(_ =>
			{
				foreach (var where in entry.Item2.Split(',').Where(w => w.Contains(":")))
				{
					var parts = where.Split(':');
					bool good = false;
					Try(() =>
					{
						Begin(Link.Connect(parts[0], int.Parse(parts[1]), certificate, 4000));
						good = true;
					});
					if (good)
						break;
				}
				lock (gate)
					trying.Remove(entry.Item1.Id);
			});
	}

	// While a code is shown, connects to the computers around, so that it can be typed there even when a firewall keeps
	// them out here.
	void Invite()
	{
		List<Found> around;
		lock (gate)
		{
			if (code == null || DateTime.UtcNow > codeUntil)
				return;
			around = found.Values.Where(f => !Settings.Peers.Any(p => p.Id == f.Id && !p.Forgotten) && !links.Any(l => l.Id == f.Id && !l.Closed) && trying.Add(f.Id)).ToList();
		}
		foreach (var f in around)
			ThreadPool.QueueUserWorkItem(_ =>
			{
				Try(() => Begin(Link.Connect(f.Address, f.Port, certificate, 4000), "pair"));
				lock (gate)
					trying.Remove(f.Id);
			});
	}

	// ---- Talking ----

	void Begin(Link link, string way = null)
	{
		lock (gate)
			links.Add(link);
		link.Start((l, m) => Heard(l, m, way), Ended);
		link.Send("hello " + Link.Protocol + " " + Settings.Id + " " + port + " " + Version, Settings.Name);
	}

	void Ended(Link link)
	{
		lock (gate)
		{
			links.Remove(link);
			foreach (var e in engines)
				e.Gone(link);
			// Version 0.6.0 hangs up on strangers without a word.
			var peer = Settings.Peers.FirstOrDefault(p => p.Id == link.Id);
			if (link.Trusted && peer != null && !links.Any(l => l.Id == link.Id && l.Trusted && !l.Closed))
			{
				peer.Rejected = DateTime.UtcNow - link.Since < TimeSpan.FromSeconds(2) ? peer.Rejected + 1 : 0;
				if (peer.Rejected >= 4)
					Forget(link);
			}
		}
		worker.Drop(link, null);
		if (link.Trusted)
			Log.Write(link.Name + " is gone");
		Changed();
	}

	void Heard(Link link, Message m, string way)
	{
		switch (m.Head[0])
		{
			case "hello":
				Greeted(link, m, way);
				return;
			case "pair":
				Pairing(link, m);
				return;
			case "paired":
				Paired(link, m);
				return;
			case "refused":
				link.Doing = "refused";
				Changed();
				return;
			case "stranger":
			case "remove":
				// It was removed there, now or while this computer was off. Here it goes as well: one side alone is of no
				// use. While a code is typed this is no news.
				if (link.Trusted)
				{
					Log.Write(link.Name + " has removed this computer");
					Unpair(link.Id);
				}
				return;
		}
		if (!link.Trusted)
		{
			// It may not know yet that it is one, and is told so.
			if (++link.Ignored > 20)
				throw new InvalidDataException("a stranger wants something");
			return;
		}
		switch (m.Head[0])
		{
			case "ping": break;
			case "info":
				link.Shares = m.Head[1] == "1";
				var lines = m.Text.Split('\n');
				link.Gpu = lines[0];
				link.Doing = lines.Length > 1 ? lines[1] : "";
				break;
			case "job":
				// Another version of the engine would read the files differently.
				if (Fits(link.Version))
					worker.Offer(link, Word(m.Head[1]), long.Parse(m.Head[2]), m.Text);
				else
					link.Send("state " + Word(m.Head[1]) + " 3 0");
				break;
			case "busy": worker.Busy(link, Word(m.Head[1]), m.Head[2] == "1"); break;
			case "drop": worker.Drop(link, Word(m.Head[1])); break;
			case "file":
				Received.Put(m.Head[1], Pack.Unpacked(m.Body, 4L << 30));
				worker.Arrived(m.Head[1]);
				break;
			case "need": Give(link, m); break;
			case "state":
				{
					var engine = Find(m.Head[1]);
					if (engine != null)
						engine.State(link, int.Parse(m.Head[2]).ToString(), long.Parse(m.Head[3]).ToString());
					break;
				}
			case "film":
				{
					var engine = Find(m.Head[1]);
					long revision = long.Parse(m.Head[2]);
					if (engine == null || engine.Revision != revision)
						break;
					var file = Path.Combine(films, engine.Job + "-" + link.Id + "-" + revision + "-" + long.Parse(m.Head[3]));
					File.WriteAllBytes(file, Pack.Unpacked(m.Body, 4L << 30));
					engine.Film(link, revision, file);
					foreach (var old in new DirectoryInfo(films).GetFiles())
						if (old.LastWriteTimeUtc < DateTime.UtcNow.AddSeconds(-60))
							Try(old.Delete);
					break;
				}
		}
	}

	// The first two numbers tell how scenes are written. Whoever changes the files or the structures of spektra.h in a
	// version that only differs in the third has to change this.
	bool Fits(string other)
	{
		Func<string, string> first = v => string.Join(".", v.Split('.').Take(2));
		return first(other) == first(Version) && other != "0.6.0";      // that one wants exactly its own
	}

	static string Word(string text)
	{
		if (!Regex.IsMatch(text, "^[0-9a-f]{12}$"))
			throw new InvalidDataException("a name is damaged");
		return text;
	}

	void Greeted(Link link, Message m, string way)
	{
		if (m.Head.Length < 5 || m.Head[1] != Link.Protocol.ToString() || !Regex.IsMatch(m.Head[2], "^[0-9a-f]{32}$"))
			throw new InvalidDataException("another version of the program");
		if (m.Head[2] == Settings.Id)
		{
			link.Close();
			return;
		}
		link.Id = m.Head[2];
		link.Version = m.Head[4];
		link.Name = new string(m.Text.Where(c => !char.IsControl(c)).Take(40).ToArray());
		int there = int.Parse(m.Head[3]);
		if (link.Outgoing && way != null)
			Seen(link.Id, link.Name, link.Address, there, way);
		// Here only the code counts, even when one side still remembers the other.
		if (way == "pair")
			return;
		Peer peer;
		lock (gate)
			peer = Settings.Peers.FirstOrDefault(p => p.Id == link.Id);
		if (peer == null || !Code.Same(peer.Certificate, link.Remote))
		{
			// Nothing but a code helps now. A connection that only asked who is there ends.
			if (way != null)
				link.Close();
			else
				link.Send("stranger");
			return;
		}
		Trust(link, peer, there);
	}

	// It is asked again now and then: maybe it only was a mistake.
	void Forget(Link link)
	{
		lock (gate)
			foreach (var peer in Settings.Peers.Where(p => p.Id == link.Id && p.Certificate == link.Remote))
			{
				if (!peer.Forgotten)
					Log.Write(peer.Name + " does not know this computer any more");
				peer.Forgotten = true;
				peer.AskAgain = DateTime.UtcNow.AddMinutes(1);
			}
		Changed();
	}

	void Trust(Link link, Peer peer, int there)
	{
		lock (gate)
		{
			peer.Name = link.Name;
			Remember(peer, link.Address, there);
			// Both may have connected at the same time. Both keep the one that the smaller number began.
			bool mine = string.CompareOrdinal(Settings.Id, link.Id) < 0;
			foreach (var other in links.Where(l => l != link && l.Id == link.Id && l.Trusted && !l.Closed).ToList())
				if (link.Outgoing == mine || other.Outgoing != mine)
					other.Close();
				else
				{
					link.Close();
					return;
				}
			link.Trusted = true;
			link.Since = DateTime.UtcNow;
		}
		Settings.Save();
		Log.Write(link.Name + " is connected through " + link.Address);
		TellAll();
		Engine[] all;
		lock (gate)
			all = engines.ToArray();
		foreach (var e in all)
			if (e.List != null)
				Offer(e, link);
		Changed();
	}

	// ---- Pairing ----

	public string NewCode()
	{
		lock (gate)
		{
			code = Code.Fresh();
			codeUntil = DateTime.UtcNow.AddMinutes(10);
			codeTries = 0;
			return code;
		}
	}

	public void NoCode()
	{
		lock (gate)
			code = null;
	}

	// With the code that the other computer shows. Returns null, or what went wrong.
	public string Pair(string address, string typed)
	{
		int there = Link.Port;
		var parts = address.Trim().Split(':');
		if (parts.Length == 2 && !int.TryParse(parts[1], out there) || parts.Length > 2 || parts[0].Length == 0)
			return "This is no address.";
		Link link = null;
		try
		{
			link = Link.Connect(parts[0], there, certificate, 6000);
			Begin(link, "pair");
		}
		catch (Exception) { }
		// A firewall may keep us out there. A computer that shows a code also connects to others by itself.
		for (int i = 0; i < 80 && link == null; ++i)
		{
			lock (gate)
				link = links.FirstOrDefault(l => !l.Outgoing && !l.Trusted && !l.Closed && l.Id != null && l.Address == parts[0]);
			if (link == null)
				Thread.Sleep(100);
		}
		if (link == null)
			return "There is no answer from this address. Is Octa Network running there, and does the firewall let it through?";
		for (int i = 0; i < 50 && link.Id == null && !link.Closed; ++i)
			Thread.Sleep(100);
		if (link.Id == null)
		{
			link.Close();
			return "The other computer runs another version of Octa Network.";
		}
		pending[link] = typed;
		link.Doing = "";
		link.Send("pair " + Code.Proof(typed, "typed", print, link.Remote));
		for (int i = 0; i < 100 && !link.Trusted && !link.Closed && link.Doing != "refused"; ++i)
			Thread.Sleep(100);
		string unused;
		pending.TryRemove(link, out unused);
		if (link.Trusted)
			return null;
		link.Close();
		return "The code is not right, or it is older than ten minutes.";
	}
	readonly ConcurrentDictionary<Link, string> pending = new ConcurrentDictionary<Link, string>();

	void Pairing(Link link, Message m)
	{
		string now = null;
		lock (gate)
			if (code != null && DateTime.UtcNow < codeUntil && ++codeTries <= 5)
				now = code;
		if (now == null || link.Id == null || !Code.Same(m.Head[1], Code.Proof(now, "typed", link.Remote, print)))
		{
			Thread.Sleep(500);
			link.Send("refused");
			return;
		}
		lock (gate)
			code = null;        // good for one computer
		link.Send("paired " + Code.Proof(now, "shown", link.Remote, print));
		Welcome(link);
	}

	void Paired(Link link, Message m)
	{
		string typed;
		if (!pending.TryGetValue(link, out typed) || !Code.Same(m.Head[1], Code.Proof(typed, "shown", print, link.Remote)))
			throw new InvalidDataException("the other computer does not know the code");
		Welcome(link);
	}

	void Welcome(Link link)
	{
		Peer peer;
		lock (gate)
		{
			Settings.Peers.RemoveAll(p => p.Id == link.Id);
			Settings.Peers.Add(peer = new Peer { Id = link.Id, Name = link.Name, Certificate = link.Remote });
		}
		Settings.Save();        // whatever becomes of this connection
		Log.Write("paired with " + link.Name);
		Trust(link, peer, Link.Port);
	}

	public void Unpair(string id)
	{
		Link[] gone;
		lock (gate)
		{
			Settings.Peers.RemoveAll(p => p.Id == id);
			gone = links.Where(l => l.Id == id).ToArray();
		}
		Settings.Save();
		foreach (var link in gone)
		{
			worker.Drop(link, null);
			if (!link.Trusted)
				continue;
			// Tells the other one, which then hangs up.
			link.Trusted = false;
			link.Send("remove");
			var last = link;
			ThreadPool.QueueUserWorkItem(_ =>
			{
				Thread.Sleep(3000);
				last.Close();
			});
		}
		Changed();
	}

	public void Enable(string id, bool enabled)
	{
		lock (gate)
			foreach (var p in Settings.Peers.Where(p => p.Id == id))
				p.Enabled = enabled;
		Settings.Save();
		TellAll();
		Engine[] all;
		Link link;
		lock (gate)
		{
			all = engines.ToArray();
			link = links.FirstOrDefault(l => l.Id == id && l.Trusted);
		}
		if (link == null)
			return;
		if (!enabled)
			worker.Drop(link, null);
		foreach (var e in all)
			if (!enabled)
				link.Send("drop " + e.Job);
			else if (e.List != null)
				Offer(e, link);
	}

	bool IsEnabled(string id)
	{
		lock (gate)
			return Settings.Peers.Any(p => p.Id == id && p.Enabled);
	}

	// ---- Scenes of this computer ----

	internal void Add(Engine engine)
	{
		lock (gate)
			engines.Add(engine);
		Changed();
	}

	internal void Remove(Engine engine)
	{
		Link[] all;
		lock (gate)
		{
			engines.Remove(engine);
			all = links.Where(l => l.Trusted).ToArray();
		}
		foreach (var link in all)
			link.Send("drop " + engine.Job);
		Changed();
	}

	Engine Find(string job)
	{
		lock (gate)
			return engines.FirstOrDefault(e => e.Job == job);
	}

	internal void Offer(Engine engine, Link to)
	{
		Link[] all;
		lock (gate)
			all = to != null ? new[] { to } : links.Where(l => l.Trusted && !l.Closed).ToArray();
		foreach (var link in all)
			if (IsEnabled(link.Id))
			{
				// Files of an older state that nobody needs now would only be in the way.
				link.Forget(name => name.StartsWith(engine.Job + "/", StringComparison.Ordinal) && !engine.List.Contains(name.Substring(13)));
				link.Send("job " + engine.Job + " " + engine.Revision, engine.List);
			}
	}

	internal void TellBusy(Engine engine)
	{
		Link[] all;
		lock (gate)
			all = links.Where(l => l.Trusted).ToArray();
		foreach (var link in all)
			link.Send("busy " + engine.Job + " " + (engine.Busy ? 1 : 0));
	}

	void Give(Link link, Message m)
	{
		var engine = Find(m.Head[1]);
		if (engine == null || !IsEnabled(link.Id))
			return;
		foreach (var hash in m.Text.Split('\n'))
			// Only what belongs to the scene that was offered.
			if (Store.IsHash(hash) && engine.List.Contains(hash) && Own.Has(hash))
			{
				var wanted = hash;
				link.SendLatest(engine.Job + "/" + wanted, "file " + wanted, () =>
				{
					try
					{
						return Pack.Packed(Own.Get(wanted));
					}
					catch (IOException)
					{
						return null;
					}
				});
			}
	}

	// ---- This computer ----

	[StructLayout(LayoutKind.Sequential)] struct LastInput { public uint Size, Time; }
	[DllImport("user32.dll")] static extern bool GetLastInputInfo(ref LastInput info);

	static bool IsIdle()
	{
		var info = new LastInput { Size = 8 };
		return GetLastInputInfo(ref info) && unchecked((uint)Environment.TickCount - info.Time) > 180000;
	}

	// Why this computer does not help now, or null.
	public string Reason
	{
		get
		{
			if (!Settings.Share)
				return "sharing is off";
			lock (gate)
				if (engines.Any(e => e.Busy && e.List != null))
					return "it is rendering a scene of its own";
			if (Settings.OnlyIdle && !IsIdle())
				return "somebody is using it";
			int hour = DateTime.Now.Hour, from = Settings.FromHour, to = Settings.ToHour;
			if (from != to && !(from < to ? hour >= from && hour < to : hour >= from || hour < to))
				return "it helps from " + from + ":00 to " + to + ":00";
			return null;
		}
	}

	internal bool MayHelp { get { return Reason == null; } }
	public string HelpsWhom { get { return worker.HelpsWhom; } }
	// Bytes sent to and received from all others that are connected now.
	public string Traffic
	{
		get
		{
			lock (gate)
				return links.Where(l => l.Trusted).Sum(l => l.Sent) / 1000000 + " MB sent, " + links.Where(l => l.Trusted).Sum(l => l.Received) / 1000000 + " MB received";
		}
	}
	public long HelpedSamples { get { return worker.Samples; } }
	public string Gpu { get { return worker.Gpu; } }
	public bool CanBeReached { get { return listener != null; } }

	internal void TellAll()
	{
		Link[] all;
		lock (gate)
			all = links.Where(l => l.Trusted).ToArray();
		foreach (var link in all)
		{
			var reason = IsEnabled(link.Id) ? Reason : "sharing with this computer is off";
			var whom = worker.HelpsWhom;
			link.Send("info " + (reason == null ? 1 : 0), worker.Gpu + "\n" + (reason ?? (whom != null ? "rendering for " + whom : "")));
		}
	}

	// ---- For the window ----

	public class Row
	{
		public string Id, Name, State, Detail, Address;
		public bool Connected, Enabled, Renders, SameVersion = true;
		public long Samples;
	}

	public List<Row> Computers()
	{
		lock (gate)
			return Settings.Peers.OrderBy(p => p.Name).Select(p =>
			{
				var link = links.FirstOrDefault(l => l.Id == p.Id && l.Trusted && !l.Closed);
				var row = new Row { Id = p.Id, Name = p.Name, Enabled = p.Enabled, Connected = link != null };
				if (link == null)
				{
					row.State = p.Forgotten ? "does not know this computer any more, connect again with a code" : "not reachable";
					return row;
				}
				row.Address = link.Address;
				row.Detail = link.Gpu;
				row.SameVersion = Fits(link.Version);
				row.Samples = engines.Sum(e => e.SamplesOf(p.Id));
				row.Renders = engines.Any(e => e.IsRendering(p.Id));
				row.State = !row.SameVersion ? "has version " + link.Version + ", this one " + Version + ". Update the older one" : !p.Enabled ? "switched off here" : row.Renders ? "rendering for you, " + row.Samples + " samples"
					: link.Shares ? link.Doing.Length > 0 && link.Doing != "rendering for " + Settings.Name ? link.Doing : row.Samples > 0 ? "ready, gave " + row.Samples + " samples" : "ready" : "busy: " + link.Doing;
				return row;
			}).ToList();
	}

	public List<Found> Strangers()
	{
		lock (gate)
			return found.Values.Where(f => !Settings.Peers.Any(p => p.Id == f.Id && !p.Forgotten)).OrderBy(f => f.Name).ToList();
	}

	public string Scene
	{
		get
		{
			lock (gate)
			{
				var busy = engines.FirstOrDefault(e => e.Busy && e.List != null);
				return busy == null ? null : busy.Name;
			}
		}
	}
}

} // namespace Octa
