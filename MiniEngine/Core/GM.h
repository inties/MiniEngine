#pragma once

#include <functional>
#include <string>
#include <vector>
#include <nlohmann/json.hpp>

namespace GM
{
    using Json = nlohmann::json;
    using Reply = std::function<void(Json)>;
    using Handler = std::function<void(const Json&, Reply)>;

    struct Parameter
    {
        std::string name;
        std::string type;
        std::string description;
        bool required = true;
        bool positional = false;
    };

    void Register(std::string name, std::string description, std::vector<Parameter> parameters, Handler handler);
    Json Success(Json result);
    Json Error(std::string message);
    void Execute(const std::string& request, Reply reply);

    bool Start();
    void Stop();
    void Process();
}

