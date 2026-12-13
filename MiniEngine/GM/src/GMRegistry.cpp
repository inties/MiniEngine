#include "GM.h"

#include <atomic>
#include <cmath>
#include <map>
#include <mutex>

namespace GM
{
    namespace
    {
        const char* ParameterTypeName(ParameterType type)
        {
            switch (type)
            {
            case ParameterType::String: return "string";
            case ParameterType::Path:   return "path";
            case ParameterType::Float3: return "float3";
            case ParameterType::Number: return "number";
            case ParameterType::Int:    return "int";
            case ParameterType::Bool:   return "bool";
            default:                    return "string";
            }
        }

        bool IsAbsolutePathText(const std::string& path)
        {
            if (path.empty() || path.find('\0') != std::string::npos)
                return false;
            if (path.size() >= 3 &&
                ((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) &&
                path[1] == ':' && (path[2] == '\\' || path[2] == '/'))
                return true;
            if (path.size() >= 2 &&
                ((path[0] == '\\' && path[1] == '\\') || (path[0] == '/' && path[1] == '/')))
                return true;
            return false;
        }

        bool MatchesType(const Value& value, ParameterType type)
        {
            switch (type)
            {
            case ParameterType::String:
                return value.IsString();

            case ParameterType::Path:
                return value.IsString() && IsAbsolutePathText(value.AsString());

            case ParameterType::Float3:
                if (!value.IsArray() || value.AsArray().size() != 3)
                    return false;
                for (const auto& component : value.AsArray())
                {
                    if (!component.IsNumber() || !std::isfinite(static_cast<float>(component.AsDouble())))
                        return false;
                }
                return true;

            case ParameterType::Number:
                return value.IsNumber() && std::isfinite(value.AsDouble());

            case ParameterType::Int:
                return value.IsInt();

            case ParameterType::Bool:
                return value.IsBool();

            default:
                return false;
            }
        }

        struct CommandEntry
        {
            Value Metadata;
            std::vector<Parameter> Parameters;
            Handler Execute;
        };
    }

    Value Value::MakeArray(Array items)
    {
        Value value;
        value.m_Kind = Kind::Array;
        value.m_Array = std::move(items);
        return value;
    }

    Value Value::MakeObject(Object fields)
    {
        Value value;
        value.m_Kind = Kind::Object;
        value.m_Object = std::move(fields);
        return value;
    }

    const Value* Value::Find(const std::string& key) const
    {
        if (m_Kind != Kind::Object)
            return nullptr;
        const auto it = m_Object.find(key);
        return it == m_Object.end() ? nullptr : &it->second;
    }

    bool Value::TryGetString(const std::string& key, std::string& out) const
    {
        const Value* value = Find(key);
        if (!value || !value->IsString())
            return false;
        out = value->AsString();
        return true;
    }

    bool Value::TryGetDouble(const std::string& key, double& out) const
    {
        const Value* value = Find(key);
        if (!value || !value->IsNumber())
            return false;
        out = value->AsDouble();
        return true;
    }

    bool Value::TryGetInt(const std::string& key, int64_t& out) const
    {
        const Value* value = Find(key);
        if (!value || !value->IsInt())
            return false;
        out = value->AsInt();
        return true;
    }

    bool Value::TryGetBool(const std::string& key, bool& out) const
    {
        const Value* value = Find(key);
        if (!value || !value->IsBool())
            return false;
        out = value->AsBool();
        return true;
    }

    struct Reply::State
    {
        std::function<void(bool ok, Value payload)> Deliver;
        std::function<void()> OnCancel;
        std::atomic<bool> Completed{ false };
        std::atomic<bool> Cancelled{ false };
        std::mutex Mutex;

        void Finish(bool ok, Value payload)
        {
            if (Cancelled.load(std::memory_order_acquire))
                return;
            if (Completed.exchange(true, std::memory_order_acq_rel))
                return;

            std::function<void(bool, Value)> deliver;
            {
                std::lock_guard<std::mutex> lock(Mutex);
                OnCancel = nullptr;
                if (!Cancelled.load(std::memory_order_acquire))
                    deliver = std::move(Deliver);
            }
            if (deliver)
                deliver(ok, std::move(payload));
        }

        void Cancel()
        {
            if (Cancelled.exchange(true, std::memory_order_acq_rel))
                return;

            std::function<void()> onCancel;
            {
                std::lock_guard<std::mutex> lock(Mutex);
                Deliver = nullptr;
                onCancel = std::move(OnCancel);
            }
            if (onCancel)
                onCancel();
        }
    };

    // Sentinel owned solely by command-side Reply copies; auto-fails if all copies drop unanswered.
    struct Reply::Responder
    {
        std::shared_ptr<Reply::State> SharedState;

        explicit Responder(std::shared_ptr<Reply::State> state) : SharedState(std::move(state)) {}

        ~Responder()
        {
            if (SharedState)
                SharedState->Finish(false, Value(u8"命令未返回响应。"));
        }
    };

    void Reply::Succeed(Value result) const
    {
        if (m_Responder && m_Responder->SharedState)
            m_Responder->SharedState->Finish(true, std::move(result));
    }

    void Reply::Fail(std::string message) const
    {
        if (m_Responder && m_Responder->SharedState)
            m_Responder->SharedState->Finish(false, Value(std::move(message)));
    }

    bool Reply::IsActive() const
    {
        if (!m_Responder || !m_Responder->SharedState)
            return false;
        const auto& state = m_Responder->SharedState;
        return !state->Cancelled.load(std::memory_order_acquire)
            && !state->Completed.load(std::memory_order_acquire);
    }

    void Reply::SetCancelCallback(std::function<void()> onCancel) const
    {
        if (!m_Responder || !m_Responder->SharedState)
            return;

        auto& state = m_Responder->SharedState;
        bool invokeNow = false;
        {
            std::lock_guard<std::mutex> lock(state->Mutex);
            if (state->Cancelled.load(std::memory_order_acquire))
                invokeNow = true;
            else if (!state->Completed.load(std::memory_order_acquire))
                state->OnCancel = std::move(onCancel);
        }
        if (invokeNow && onCancel)
            onCancel();
    }

    ReplyHandle ReplyHandle::Create(std::function<void(bool ok, Value payload)> deliver)
    {
        auto state = std::make_shared<Reply::State>();
        state->Deliver = std::move(deliver);
        return ReplyHandle(std::move(state));
    }

    Reply ReplyHandle::GetReply() const
    {
        if (!m_State)
            return Reply();
        return Reply(std::make_shared<Reply::Responder>(m_State));
    }

    void ReplyHandle::Cancel() const
    {
        if (m_State)
            m_State->Cancel();
    }

    bool ReplyHandle::IsActive() const
    {
        return m_State
            && !m_State->Cancelled.load(std::memory_order_acquire)
            && !m_State->Completed.load(std::memory_order_acquire);
    }

    struct Registry::Impl
    {
        std::map<std::string, CommandEntry> Commands;
    };

    Registry::Registry() : m_Impl(std::make_unique<Impl>())
    {
        Register("help", u8"查询可用命令或参数。",
            { { "command", ParameterType::String, u8"要查询的命令名。", false, true } },
            [this](const Value& args, Reply reply)
            {
                if (const Value* target = args.Find("command"))
                {
                    const std::string& name = target->AsString();
                    const auto command = m_Impl->Commands.find(name);
                    if (command == m_Impl->Commands.end())
                        reply.Fail(u8"未知命令。" + name);
                    else
                        reply.Succeed(command->second.Metadata);
                    return;
                }

                Value::Array descriptions;
                descriptions.reserve(m_Impl->Commands.size());
                for (const auto& entry : m_Impl->Commands)
                    descriptions.push_back(entry.second.Metadata);
                reply.Succeed(Value::MakeArray(std::move(descriptions)));
            });
    }

    Registry::~Registry() = default;

    void Registry::Register(std::string name, std::string description, std::vector<Parameter> parameters, Handler handler)
    {
        Value::Array params;
        params.reserve(parameters.size());
        for (const auto& parameter : parameters)
        {
            params.push_back(Value::MakeObject({
                { "name", parameter.Name },
                { "type", ParameterTypeName(parameter.Type) },
                { "description", parameter.Description },
                { "required", parameter.Required },
                { "positional", parameter.Positional }
            }));
        }

        Value metadata = Value::MakeObject({
            { "name", name },
            { "description", std::move(description) },
            { "parameters", Value::MakeArray(std::move(params)) }
        });

        m_Impl->Commands[std::move(name)] = CommandEntry{
            std::move(metadata),
            std::move(parameters),
            std::move(handler)
        };
    }

    void Registry::Dispatch(const std::string& name, const Value& args, Reply reply) const
    {
        const auto command = m_Impl->Commands.find(name);
        if (command == m_Impl->Commands.end())
        {
            reply.Fail(u8"未知命令。" + name);
            return;
        }
        if (!args.IsObject())
        {
            reply.Fail(u8"命令参数必须是 JSON 对象。");
            return;
        }

        size_t matched = 0;
        for (const auto& parameter : command->second.Parameters)
        {
            const Value* value = args.Find(parameter.Name);
            if (!value && !parameter.Required)
                continue;
            if (!value || !MatchesType(*value, parameter.Type))
            {
                reply.Fail(u8"缺少参数或参数类型错误。" + parameter.Name);
                return;
            }
            ++matched;
        }
        if (matched != args.AsObject().size())
        {
            reply.Fail(u8"包含未知参数。");
            return;
        }

        try
        {
            command->second.Execute(args, reply);
        }
        catch (const std::exception& error)
        {
            reply.Fail(error.what());
        }
        catch (...)
        {
            reply.Fail(u8"命令执行发生未知异常。");
        }
    }
}
