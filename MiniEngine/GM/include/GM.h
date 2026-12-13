#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace GM
{
    class Value
    {
    public:
        enum class Kind
        {
            Null,
            Bool,
            Int,
            Number,
            String,
            Array,
            Object
        };

        using Array = std::vector<Value>;
        using Object = std::map<std::string, Value>;

        Value() : m_Kind(Kind::Null) { m_Scalar.Int = 0; }
        Value(bool value) : m_Kind(Kind::Bool) { m_Scalar.Bool = value; }
        Value(int value) : m_Kind(Kind::Int) { m_Scalar.Int = value; }
        Value(int64_t value) : m_Kind(Kind::Int) { m_Scalar.Int = value; }
        Value(uint32_t value) : m_Kind(Kind::Int) { m_Scalar.Int = static_cast<int64_t>(value); }
        Value(float value) : m_Kind(Kind::Number) { m_Scalar.Number = value; }
        Value(double value) : m_Kind(Kind::Number) { m_Scalar.Number = value; }
        Value(const char* value) : m_Kind(Kind::String), m_String(value ? value : "") { m_Scalar.Int = 0; }
        Value(std::string value) : m_Kind(Kind::String), m_String(std::move(value)) { m_Scalar.Int = 0; }

        static Value MakeArray(Array items);
        static Value MakeObject(Object fields);

        Kind GetKind() const { return m_Kind; }
        bool IsNull() const { return m_Kind == Kind::Null; }
        bool IsBool() const { return m_Kind == Kind::Bool; }
        bool IsInt() const { return m_Kind == Kind::Int; }
        bool IsNumber() const { return m_Kind == Kind::Number || m_Kind == Kind::Int; }
        bool IsString() const { return m_Kind == Kind::String; }
        bool IsArray() const { return m_Kind == Kind::Array; }
        bool IsObject() const { return m_Kind == Kind::Object; }

        bool AsBool() const { return m_Scalar.Bool; }
        int64_t AsInt() const { return m_Scalar.Int; }
        double AsDouble() const { return m_Kind == Kind::Int ? static_cast<double>(m_Scalar.Int) : m_Scalar.Number; }
        const std::string& AsString() const { return m_String; }
        const Array& AsArray() const { return m_Array; }
        const Object& AsObject() const { return m_Object; }

        const Value* Find(const std::string& key) const;
        bool TryGetString(const std::string& key, std::string& out) const;
        bool TryGetDouble(const std::string& key, double& out) const;
        bool TryGetInt(const std::string& key, int64_t& out) const;
        bool TryGetBool(const std::string& key, bool& out) const;

    private:
        Kind m_Kind = Kind::Null;
        union
        {
            bool Bool;
            int64_t Int;
            double Number;
        } m_Scalar;
        std::string m_String;
        Array m_Array;
        Object m_Object;
    };

    enum class ParameterType
    {
        String,
        Path,
        Float3,
        Number,
        Int,
        Bool
    };

    struct Parameter
    {
        std::string Name;
        ParameterType Type = ParameterType::String;
        std::string Description;
        bool Required = true;
        bool Positional = false;
    };

    class ReplyHandle;

    class Reply
    {
    public:
        Reply() = default;

        void Succeed(Value result) const;
        void Fail(std::string message) const;
        bool IsActive() const;
        void SetCancelCallback(std::function<void()> onCancel) const;

    private:
        friend class ReplyHandle;
        struct State;
        struct Responder;
        explicit Reply(std::shared_ptr<Responder> responder) : m_Responder(std::move(responder)) {}

        std::shared_ptr<Responder> m_Responder;
    };

    // Host/transport-side lifetime handle that owns cancellation without exposing Cancel() to command handlers.
    class ReplyHandle
    {
    public:
        ReplyHandle() = default;

        static ReplyHandle Create(std::function<void(bool ok, Value payload)> deliver);

        Reply GetReply() const;
        void Cancel() const;
        bool IsActive() const;

    private:
        explicit ReplyHandle(std::shared_ptr<Reply::State> state) : m_State(std::move(state)) {}

        std::shared_ptr<Reply::State> m_State;
    };

    using Handler = std::function<void(const Value& args, Reply reply)>;

    class Registry
    {
    public:
        Registry();
        ~Registry();

        Registry(const Registry&) = delete;
        Registry& operator=(const Registry&) = delete;

        void Register(std::string name, std::string description, std::vector<Parameter> parameters, Handler handler);
        void Dispatch(const std::string& name, const Value& args, Reply reply) const;

    private:
        struct Impl;
        std::unique_ptr<Impl> m_Impl;
    };

    class Server
    {
    public:
        explicit Server(Registry& registry, std::string pipePrefix = "MiniEngine.GM.");
        ~Server();

        Server(const Server&) = delete;
        Server& operator=(const Server&) = delete;

        bool Start();
        void Stop();
        void Process();

    private:
        struct Impl;
        std::unique_ptr<Impl> m_Impl;
    };
}
