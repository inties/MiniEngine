#include "SceneGMCommands.h"
#include "ImageExport.h"

#include "Camera.h"
#include "Display.h"

#include <array>
#include <cmath>

namespace
{
    GM::Value MakeFloat3Value(float x, float y, float z)
    {
        return GM::Value::MakeArray({ GM::Value(x), GM::Value(y), GM::Value(z) });
    }

    bool TryReadFloat3(const GM::Value& args, const std::string& key, std::array<float, 3>& out)
    {
        const GM::Value* value = args.Find(key);
        if (!value || !value->IsArray() || value->AsArray().size() != 3)
            return false;

        const auto& items = value->AsArray();
        for (size_t i = 0; i < 3; ++i)
        {
            if (!items[i].IsNumber())
                return false;
            out[i] = static_cast<float>(items[i].AsDouble());
        }
        return true;
    }
}

void RegisterCameraGMCommands(GM::Registry& registry, Math::Camera& camera)
{
    registry.Register("camera.get", u8"查询相机位置和单位前向量。", {},
        [&camera](const GM::Value&, GM::Reply reply)
        {
            const Math::Vector3 eye = camera.GetPosition();
            const Math::Vector3 forward = camera.GetForwardVec();
            reply.Succeed(GM::Value::MakeObject({
                { "eye", MakeFloat3Value(float(eye.GetX()), float(eye.GetY()), float(eye.GetZ())) },
                { "forward", MakeFloat3Value(float(forward.GetX()), float(forward.GetY()), float(forward.GetZ())) }
            }));
        });

    registry.Register("camera.set", u8"用世界坐标设置相机位置和目标点。",
        {
            { "eye", GM::ParameterType::Float3, u8"相机位置 X Y Z。" },
            { "target", GM::ParameterType::Float3, u8"目标位置 X Y Z。" }
        },
        [&camera](const GM::Value& args, GM::Reply reply)
        {
            std::array<float, 3> eye = {};
            std::array<float, 3> target = {};
            if (!TryReadFloat3(args, "eye", eye) || !TryReadFloat3(args, "target", target))
            {
                reply.Fail(u8"缺少有效的相机坐标参数。");
                return;
            }

            const double dx = double(target[0]) - eye[0];
            const double dy = double(target[1]) - eye[1];
            const double dz = double(target[2]) - eye[2];
            const double distance = std::hypot(std::hypot(dx, dy), dz);
            if (distance == 0.0)
            {
                reply.Fail(u8"相机位置和目标点必须不同。");
                return;
            }

            const Math::Vector3 forward(float(dx / distance), float(dy / distance), float(dz / distance));
            camera.SetLookDirection(forward, Math::Vector3(Math::kYUnitVector));
            camera.SetPosition(Math::Vector3(eye[0], eye[1], eye[2]));

            const Math::Vector3 actualForward = camera.GetForwardVec();
            reply.Succeed(GM::Value::MakeObject({
                { "eye", MakeFloat3Value(eye[0], eye[1], eye[2]) },
                { "forward", MakeFloat3Value(float(actualForward.GetX()), float(actualForward.GetY()), float(actualForward.GetZ())) }
            }));
        });
}

void RegisterScreenshotGMCommand(GM::Registry& registry)
{
    registry.Register("screenshot", u8"将当前帧保存为 PNG。",
        { { "path", GM::ParameterType::Path, u8"PNG 保存路径。", true, true } },
        [](const GM::Value& args, GM::Reply reply)
        {
            std::string path;
            if (!args.TryGetString("path", path))
            {
                reply.Fail(u8"缺少有效的截图路径参数。");
                return;
            }

            const Display::CaptureHandle handle = Display::RequestFrameCapture(
                [path, reply](const Display::FrameReadback* frame)
                {
                    if (!reply.IsActive())
                        return;

                    if (!frame)
                    {
                        reply.Fail(u8"显示已关闭，截图已取消。");
                        return;
                    }

                    std::string errorMessage;
                    if (!ImageExport::SavePixelsAsPng(
                        frame->Width, frame->Height, frame->RowPitch,
                        frame->Format, frame->Data, path, errorMessage))
                    {
                        reply.Fail(errorMessage + " " + path);
                        return;
                    }

                    reply.Succeed(GM::Value::MakeObject({
                        { "path", path },
                        { "width", frame->Width },
                        { "height", frame->Height }
                    }));
                });

            if (handle == 0)
            {
                reply.Fail(u8"无法登记截图请求。");
                return;
            }

            reply.SetCancelCallback([handle]()
            {
                Display::CancelFrameCapture(handle);
            });
        });
}
