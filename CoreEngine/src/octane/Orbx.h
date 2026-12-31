// OTOY's ORBX package.
//
// Layout: a header object with the magic "OX" and the Octane version, the contents of all files
// cut into chunks of at most 1 MiB, then a chunk table and a directory. Integers carry their
// length in the leading bits, like UTF-8: 0xxxxxxx, 10xxxxxx + 1 byte, 110xxxxx + 2, 1110xxxx + 3,
// 11110000 + 4.
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace spektra::orbx
{

using Files = std::map<std::string, std::vector<uint8_t>>;     // path with '/' -> contents

bool isPackage(const std::vector<uint8_t>& data);
// Throws spektra::Error when the structure is damaged.
Files read(const std::vector<uint8_t>& data, std::string& version);
// project.ocs is written last, as Octane does. The final ten bytes of Octane's own packages
// have an unknown meaning; they are written as zeros.
std::vector<uint8_t> write(const Files& files, const std::string& version);

} // namespace spektra::orbx
