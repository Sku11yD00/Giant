using System;
using System.Text.Json.Nodes;
using Giant;

namespace HelloGiant;

/// <summary>
/// Fades the editor's background from day-sky blue to a sunset orange and
/// back, through the same set_clear_color command the editor and the AI use.
/// </summary>
public sealed class SunsetFade : Script
{
    // Named once: each frame's call then allocates nothing (no garbage collector pauses).
    private static readonly Command SetClearColor = new("set_clear_color");

    private float _time;

    public override void OnStart()
    {
        JsonNode? info = Engine.Execute("get_engine_info");
        Engine.Log($"Hello from C#! Running on {info?["adapter"]} ({info?["backend"]}).");
    }

    public override void OnUpdate(float deltaSeconds)
    {
        _time += deltaSeconds;
        // 0 = day, 1 = sunset, over a 20 second cycle.
        float t = 0.5f - 0.5f * MathF.Cos(_time * MathF.Tau / 20f);
        using CommandArgs color = Engine.Args();
        color.Number("r"u8, Lerp(0.15f, 0.80f, t));
        color.Number("g"u8, Lerp(0.34f, 0.25f, t));
        color.Number("b"u8, Lerp(0.71f, 0.08f, t));
        Engine.Call(SetClearColor, color);
    }

    public override void OnStop() => Engine.Log("SunsetFade stopped.");

    private static float Lerp(float a, float b, float t) => a + (b - a) * t;
}
