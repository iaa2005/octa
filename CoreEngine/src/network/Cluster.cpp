#include "network/Cluster.h"

#include "network/Film.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <sstream>

namespace spektra::net
{

namespace
{

constexpr double kRest = 0.4;       // seconds without a change before others get the scene
constexpr double kDone = 5.0;       // seconds without a sample: nobody waits for the picture any more
constexpr uint32_t kLongest = 64u << 20;

double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

bool sendAll(SOCKET s, const char* data, size_t size)
{
	while (size)
	{
		const int sent = send(s, data, int(std::min<size_t>(size, 1u << 20)), 0);
		if (sent <= 0)
			return false;
		data += sent;
		size -= size_t(sent);
	}
	return true;
}

// Messages are text with their length in front.
bool sendMessage(SOCKET s, const std::string& text)
{
	const uint32_t size = uint32_t(text.size());
	return sendAll(s, reinterpret_cast<const char*>(&size), sizeof(size)) && sendAll(s, text.data(), text.size());
}

std::filesystem::path utf8(const std::string& text) { return std::filesystem::path(std::u8string(text.begin(), text.end())); }

} // namespace

Cluster::Cluster(const std::filesystem::path& folder, std::string job, LogFunction log)
	: folder_(folder), job_(std::move(job)), log_(std::move(log)), scene_(folder / "scenes")
{
	WSADATA data;
	WSAStartup(MAKEWORD(2, 2), &data);
	thread_ = std::thread([this] { run(); });
}

Cluster::~Cluster()
{
	{
		std::lock_guard lock(mutex_);
		stop_ = true;
		if (socket_ != ~uintptr_t(0))
			shutdown(SOCKET(socket_), SD_BOTH);
	}
	signal_.notify_all();
	thread_.join();
	WSACleanup();
}

void Cluster::offer(bool editing)
{
	const uint64_t revision = scene_.revision();
	{
		std::lock_guard lock(mutex_);
		rendering_ = true;
	}
	if (revision == offered_ || (editing && scene_.quietFor() < kRest))
		return;
	std::string message = "scene " + std::to_string(revision) + "\n" + scene_.manifest();
	std::lock_guard lock(mutex_);
	offered_ = revision;
	outgoing_ = std::move(message);
	busy_ = true;       // a new scene says so by itself
	arrivals_.clear();
	signal_.notify_all();
}

void Cluster::rest()
{
	std::lock_guard lock(mutex_);
	rendering_ = false;
	wanted_ = now();
}

void Cluster::collect(Renderer& renderer)
{
	// The scene changed while it was rendered: what comes belongs to another picture.
	if (scene_.revision() != offered_)
		return;
	Renderer::Film sum;
	{
		std::lock_guard lock(mutex_);
		if (!std::exchange(fresh_, false))
			return;
		for (const auto& [name, arrival] : arrivals_)
		{
			const Renderer::Film& film = arrival.film;
			if (!sum.samples)
			{
				sum = film;
				continue;
			}
			if (film.width != sum.width || film.height != sum.height || film.layers != sum.layers)
				continue;
			const auto add = [](std::vector<gpu::float4>& to, const std::vector<gpu::float4>& from) {
				for (size_t i = 0; i < to.size(); ++i)
				{
					to[i].x += from[i].x;
					to[i].y += from[i].y;
					to[i].z += from[i].z;
					to[i].w += from[i].w;
				}
			};
			add(sum.data.color, film.data.color);
			add(sum.data.albedo, film.data.albedo);
			add(sum.data.normalDepth, film.data.normalDepth);
			add(sum.data.aovs, film.data.aovs);
			sum.samples += film.samples;
		}
	}
	if (sum.samples)
		renderer.setRemoteFilm(std::move(sum));
}

std::vector<spkNetworkNode> Cluster::nodes()
{
	std::lock_guard lock(mutex_);
	return nodes_;
}

void Cluster::run()
{
	// The program may be started later or again.
	for (;;)
	{
		{
			std::unique_lock lock(mutex_);
			nodes_.clear();
			if (stop_)
				return;
		}
		uint16_t port = 0;
		std::string token;
		{
			std::ifstream in(folder_ / "service.txt");
			in >> port >> token;
		}
		const SOCKET s = port && !token.empty() ? socket(AF_INET, SOCK_STREAM, IPPROTO_TCP) : INVALID_SOCKET;
		if (s != INVALID_SOCKET)
		{
			sockaddr_in address{};
			address.sin_family = AF_INET;
			address.sin_port = htons(port);
			address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
			if (connect(s, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0 && sendMessage(s, "hello " + token + "\n" + job_))
			{
				{
					std::lock_guard lock(mutex_);
					socket_ = uintptr_t(s);
					// A new service knows nothing of the scene.
					if (offered_ && outgoing_.empty())
						outgoing_ = "scene " + std::to_string(offered_) + "\n" + scene_.manifest();
					busy_ = true;
				}
				talk(uintptr_t(s));
				std::lock_guard lock(mutex_);
				socket_ = ~uintptr_t(0);
			}
			closesocket(s);
		}
		std::unique_lock lock(mutex_);
		signal_.wait_for(lock, std::chrono::seconds(2), [this] { return stop_; });
	}
}

void Cluster::talk(uintptr_t handle)
{
	const SOCKET s = SOCKET(handle);
	std::string buffer;
	std::vector<char> part(1 << 16);
	for (;;)
	{
		std::string message;
		{
			std::lock_guard lock(mutex_);
			if (stop_)
				return;
			message = std::exchange(outgoing_, {});
			const bool busy = rendering_ || now() - wanted_ < kDone;
			if (message.empty() && offered_ && busy != busy_)
			{
				busy_ = busy;
				message = busy ? "busy 1" : "busy 0";
			}
		}
		if (!message.empty() && !sendMessage(s, message))
			return;
		fd_set set;
		FD_ZERO(&set);
		FD_SET(s, &set);
		timeval wait{ 0, 50000 };
		const int ready = select(0, &set, nullptr, nullptr, &wait);
		if (ready < 0)
			return;
		if (!ready)
			continue;
		const int got = recv(s, part.data(), int(part.size()), 0);
		if (got <= 0)
			return;
		buffer.append(part.data(), size_t(got));
		for (;;)
		{
			uint32_t size = 0;
			if (buffer.size() < sizeof(size))
				break;
			std::memcpy(&size, buffer.data(), sizeof(size));
			if (size > kLongest)
				return;
			if (buffer.size() < sizeof(size) + size)
				break;
			const std::string text = buffer.substr(sizeof(size), size);
			buffer.erase(0, sizeof(size) + size);
			try
			{
				receive(text);
			}
			catch (const std::exception& e)
			{
				if (log_)
					log_(true, std::string("network: ") + e.what());
			}
		}
	}
}

void Cluster::receive(const std::string& message)
{
	std::istringstream in(message);
	std::string line;
	std::getline(in, line);
	std::istringstream words(line);
	std::string command;
	words >> command;
	if (command == "film")
	{
		// film <revision>, then the name of the computer and the file.
		uint64_t revision = 0;
		words >> revision;
		std::string name, path;
		std::getline(in, name);
		std::getline(in, path);
		{
			std::lock_guard lock(mutex_);
			if (revision != offered_)
				return;
		}
		Arrival arrival{ revision, readFilm(utf8(path)) };
		std::lock_guard lock(mutex_);
		if (revision != offered_)
			return;
		Arrival& old = arrivals_[name];
		if (old.revision == revision && old.film.samples >= arrival.film.samples)
			return;
		old = std::move(arrival);
		fresh_ = true;
	}
	else if (command == "nodes")
	{
		// One line for every computer: state, samples, name.
		std::vector<spkNetworkNode> nodes;
		while (std::getline(in, line))
		{
			std::istringstream parts(line);
			spkNetworkNode node{};
			std::string name;
			parts >> node.state >> node.samples >> std::ws;
			std::getline(parts, name);
			std::memcpy(node.name, name.data(), std::min(name.size(), sizeof(node.name) - 1));
			nodes.push_back(node);
		}
		std::lock_guard lock(mutex_);
		nodes_ = std::move(nodes);
	}
}

} // namespace spektra::net
