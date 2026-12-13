#pragma once

#include "GM.h"

#include <string>

namespace GM
{
    namespace Protocol
    {
        bool DecodeRequest(const std::string& jsonText, std::string& command, Value& args, std::string& error);
        std::string EncodeResponse(bool ok, const Value& payload);
    }
}
