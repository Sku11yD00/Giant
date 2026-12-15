using System;
using Giant;

namespace PinTests;

/// <summary>
/// Hands .NET's own (never unloaded) ProcessExit event a handler of its own:
/// the event keeps the script, its class and so its assembly alive after
/// unloading. A leak on purpose (ScriptHost::memory's lingering_sets).
/// </summary>
public sealed class Pinner : Script
{
    public override void OnStart() => AppDomain.CurrentDomain.ProcessExit += OnExit;

    private void OnExit(object? sender, EventArgs e)
    {
    }
}
