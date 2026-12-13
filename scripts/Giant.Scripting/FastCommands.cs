using System;
using System.Buffers;
using System.Numerics;
using System.Text;
using System.Text.Json;

namespace Giant;

/// <summary>
/// A command's name, turned into UTF-8 once. Keep it in a <c>static readonly</c>
/// field and pass it to <see cref="Engine.Call(Command, in CommandArgs)"/>
/// every frame: nothing is allocated per call.
/// </summary>
public sealed class Command
{
    private readonly byte[] _utf8;

    /// <summary>Names an engine command (see docs/ai-control.md).</summary>
    public Command(string name)
    {
        ArgumentException.ThrowIfNullOrEmpty(name);
        Name = name;
        _utf8 = Encoding.UTF8.GetBytes(name);
    }

    /// <summary>The command's name.</summary>
    public string Name { get; }

    internal ReadOnlySpan<byte> Utf8 => _utf8;

    /// <inheritdoc/>
    public override string ToString() => Name;
}

/// <summary>
/// A command's arguments, written straight into a buffer the engine keeps
/// (no objects, no strings): <c>using var a = Engine.Args(); a.Number("id"u8, id);</c>.
/// One may be open at a time; dispose it (a <c>using</c>) once the call is made.
/// Names are UTF-8 literals (<c>"id"u8</c>) so they cost nothing.
/// </summary>
public ref struct CommandArgs
{
    private Utf8JsonWriter? _writer;
    private readonly int _version;

    internal CommandArgs(Utf8JsonWriter writer, int version)
    {
        _writer = writer;
        _version = version;
        writer.WriteStartObject();
    }

    private readonly Utf8JsonWriter Writer =>
        _writer != null && _version == FastCalls.Version
            ? _writer
            : throw new InvalidOperationException("these command arguments were disposed (or newer ones were opened)");

    /// <summary>A number.</summary>
    public readonly void Number(ReadOnlySpan<byte> name, double value)
    {
        FastCalls.Finite(value);
        Writer.WriteNumber(name, value);
    }

    /// <summary>A whole number (ids are these).</summary>
    public readonly void Number(ReadOnlySpan<byte> name, long value) => Writer.WriteNumber(name, value);

    /// <summary>An id or other unsigned whole number.</summary>
    public readonly void Number(ReadOnlySpan<byte> name, ulong value) => Writer.WriteNumber(name, value);

    /// <summary>True or false.</summary>
    public readonly void Bool(ReadOnlySpan<byte> name, bool value) => Writer.WriteBoolean(name, value);

    /// <summary>Text.</summary>
    public readonly void Text(ReadOnlySpan<byte> name, ReadOnlySpan<char> value) => Writer.WriteString(name, value);

    /// <summary>Text already in UTF-8 (<c>"walk"u8</c>).</summary>
    public readonly void Text(ReadOnlySpan<byte> name, ReadOnlySpan<byte> utf8) => Writer.WriteString(name, utf8);

    /// <summary>A vector as the engine writes them: <c>[x, y, z]</c>.</summary>
    public readonly void Vector(ReadOnlySpan<byte> name, Vector3 value)
    {
        Utf8JsonWriter w = Writer;
        FastCalls.Finite(value.X);
        FastCalls.Finite(value.Y);
        FastCalls.Finite(value.Z);
        w.WriteStartArray(name);
        w.WriteNumberValue(value.X);
        w.WriteNumberValue(value.Y);
        w.WriteNumberValue(value.Z);
        w.WriteEndArray();
    }

    /// <summary>A world position in full (double) precision: <c>[x, y, z]</c> in metres.</summary>
    public readonly void Position(ReadOnlySpan<byte> name, WorldPosition value)
    {
        Utf8JsonWriter w = Writer;
        FastCalls.Finite(value.X);
        FastCalls.Finite(value.Y);
        FastCalls.Finite(value.Z);
        w.WriteStartArray(name);
        w.WriteNumberValue(value.X);
        w.WriteNumberValue(value.Y);
        w.WriteNumberValue(value.Z);
        w.WriteEndArray();
    }

    /// <summary>A rotation as a quaternion: <c>[x, y, z, w]</c>.</summary>
    public readonly void Rotation(ReadOnlySpan<byte> name, Quaternion value)
    {
        Utf8JsonWriter w = Writer;
        FastCalls.Finite(value.X);
        FastCalls.Finite(value.Y);
        FastCalls.Finite(value.Z);
        FastCalls.Finite(value.W);
        w.WriteStartArray(name);
        w.WriteNumberValue(value.X);
        w.WriteNumberValue(value.Y);
        w.WriteNumberValue(value.Z);
        w.WriteNumberValue(value.W);
        w.WriteEndArray();
    }

    /// <summary>Opens an object argument; close it with <see cref="EndObject"/>.</summary>
    public readonly void BeginObject(ReadOnlySpan<byte> name) => Writer.WriteStartObject(name);

    /// <summary>Closes the object <see cref="BeginObject"/> opened.</summary>
    public readonly void EndObject() => Writer.WriteEndObject();

    /// <summary>Opens a list argument; add with the <c>Item</c> methods, close with <see cref="EndList"/>.</summary>
    public readonly void BeginList(ReadOnlySpan<byte> name) => Writer.WriteStartArray(name);

    /// <summary>A number in the open list.</summary>
    public readonly void Item(double value)
    {
        FastCalls.Finite(value);
        Writer.WriteNumberValue(value);
    }

    /// <summary>A whole number in the open list.</summary>
    public readonly void Item(long value) => Writer.WriteNumberValue(value);

    /// <summary>Text in the open list.</summary>
    public readonly void Item(ReadOnlySpan<char> value) => Writer.WriteStringValue(value);

    /// <summary>Closes the list <see cref="BeginList"/> opened.</summary>
    public readonly void EndList() => Writer.WriteEndArray();

    internal readonly ReadOnlySpan<byte> Finish()
    {
        Utf8JsonWriter w = Writer;
        if (w.CurrentDepth != 1)
        {
            throw new InvalidOperationException("an object or list in these command arguments was not closed");
        }
        w.WriteEndObject();
        w.Flush();
        return FastCalls.Written;
    }

    /// <summary>Lets the buffer be used by the next arguments.</summary>
    public void Dispose()
    {
        if (_writer != null && _version == FastCalls.Version)
        {
            FastCalls.Close();
        }
        _writer = null;
    }
}

/// <summary>
/// A command's answer, read where the engine left it: nothing is copied
/// or allocated. Good until the next command call; read what you need first.
/// </summary>
public readonly ref struct CommandReply
{
    private readonly int _call;

    internal CommandReply(ReadOnlySpan<byte> json, int call)
    {
        Json = json;
        _call = call;
    }

    /// <summary>The answer's JSON (UTF-8).</summary>
    public ReadOnlySpan<byte> Json { get; }

    /// <summary>The answer as a whole, to look into.</summary>
    public JsonPart Root
    {
        get
        {
            if (_call != FastCalls.Calls)
            {
                throw new InvalidOperationException("a command was called since this reply: its answer is gone");
            }
            return new JsonPart(Json);
        }
    }

    /// <summary>A part of the answer by name (<c>reply["position"u8]</c>).</summary>
    public JsonPart this[ReadOnlySpan<byte> name] => Root[name];
}

/// <summary>A part of a command's answer (a value, object or list), read in place.</summary>
public readonly ref struct JsonPart
{
    private readonly ReadOnlySpan<byte> _json; // exactly this value's JSON (empty: missing)

    internal JsonPart(ReadOnlySpan<byte> json) => _json = json;

    /// <summary>False when the answer had no such part.</summary>
    public bool Exists => !_json.IsEmpty;

    /// <summary>The part's JSON (UTF-8).</summary>
    public ReadOnlySpan<byte> Json => _json;

    /// <summary>The value named <paramref name="name"/> of this object (missing: <see cref="Exists"/> is false).</summary>
    public JsonPart this[ReadOnlySpan<byte> name]
    {
        get
        {
            if (_json.IsEmpty)
            {
                return default;
            }
            var reader = new Utf8JsonReader(_json);
            if (!reader.Read() || reader.TokenType != JsonTokenType.StartObject)
            {
                return default;
            }
            while (reader.Read() && reader.TokenType == JsonTokenType.PropertyName)
            {
                bool match = reader.ValueTextEquals(name);
                reader.Read();
                if (match)
                {
                    (int start, int length) = ValueOf(ref reader);
                    return new JsonPart(_json.Slice(start, length));
                }
                reader.Skip();
            }
            return default;
        }
    }

    /// <summary>Item <paramref name="index"/> of this list (missing: <see cref="Exists"/> is false).</summary>
    public JsonPart this[int index]
    {
        get
        {
            if (_json.IsEmpty || index < 0)
            {
                return default;
            }
            var reader = new Utf8JsonReader(_json);
            if (!reader.Read() || reader.TokenType != JsonTokenType.StartArray)
            {
                return default;
            }
            for (int i = 0; reader.Read() && reader.TokenType != JsonTokenType.EndArray; ++i)
            {
                if (i == index)
                {
                    (int start, int length) = ValueOf(ref reader);
                    return new JsonPart(_json.Slice(start, length));
                }
                reader.Skip();
            }
            return default;
        }
    }

    /// <summary>How many items this list holds (0 if it is not one).</summary>
    public int Count
    {
        get
        {
            if (_json.IsEmpty)
            {
                return 0;
            }
            var reader = new Utf8JsonReader(_json);
            if (!reader.Read() || reader.TokenType != JsonTokenType.StartArray)
            {
                return 0;
            }
            int count = 0;
            while (reader.Read() && reader.TokenType != JsonTokenType.EndArray)
            {
                reader.Skip();
                ++count;
            }
            return count;
        }
    }

    /// <summary>The number; <paramref name="fallback"/> when missing or not a number.</summary>
    public double Number(double fallback = 0.0)
    {
        var reader = new Utf8JsonReader(_json);
        return !_json.IsEmpty && reader.Read() && reader.TokenType == JsonTokenType.Number && reader.TryGetDouble(out double v) ? v : fallback;
    }

    /// <summary>The whole number; <paramref name="fallback"/> when missing or not one.</summary>
    public long Whole(long fallback = 0)
    {
        var reader = new Utf8JsonReader(_json);
        return !_json.IsEmpty && reader.Read() && reader.TokenType == JsonTokenType.Number && reader.TryGetInt64(out long v) ? v : fallback;
    }

    /// <summary>An id (unsigned whole number); <paramref name="fallback"/> when missing or not one.</summary>
    public ulong Id(ulong fallback = 0)
    {
        var reader = new Utf8JsonReader(_json);
        return !_json.IsEmpty && reader.Read() && reader.TokenType == JsonTokenType.Number && reader.TryGetUInt64(out ulong v) ? v : fallback;
    }

    /// <summary>True or false; <paramref name="fallback"/> when missing or neither.</summary>
    public bool Bool(bool fallback = false)
    {
        var reader = new Utf8JsonReader(_json);
        if (_json.IsEmpty || !reader.Read())
        {
            return fallback;
        }
        return reader.TokenType switch
        {
            JsonTokenType.True => true,
            JsonTokenType.False => false,
            _ => fallback,
        };
    }

    /// <summary>A <c>[x, y, z]</c> list as a vector (missing parts: <paramref name="fallback"/>'s).</summary>
    public Vector3 Vector(Vector3 fallback = default) =>
        new((float)this[0].Number(fallback.X), (float)this[1].Number(fallback.Y), (float)this[2].Number(fallback.Z));

    /// <summary>A <c>[x, y, z]</c> list as a world position in full precision (far from the origin, a float vector would round).</summary>
    public WorldPosition Position() => new(this[0].Number(), this[1].Number(), this[2].Number());

    /// <summary>A <c>[x, y, z, w]</c> list as a rotation (missing: no turn).</summary>
    public Quaternion Rotation() =>
        Count == 4 ? new((float)this[0].Number(), (float)this[1].Number(), (float)this[2].Number(), (float)this[3].Number(1.0))
                   : Quaternion.Identity;

    /// <summary>Whether this is text equal to <paramref name="utf8"/> (compares in place).</summary>
    public bool TextIs(ReadOnlySpan<byte> utf8)
    {
        var reader = new Utf8JsonReader(_json);
        return !_json.IsEmpty && reader.Read() && reader.TokenType == JsonTokenType.String && reader.ValueTextEquals(utf8);
    }

    /// <summary>The text as a string (allocates: for the odd read, not every frame).</summary>
    public string? Text()
    {
        var reader = new Utf8JsonReader(_json);
        return !_json.IsEmpty && reader.Read() && reader.TokenType == JsonTokenType.String ? reader.GetString() : null;
    }

    // Where the value the reader is on lies in its source (the reader is left at the value's end).
    private static (int Start, int Length) ValueOf(ref Utf8JsonReader reader)
    {
        int start = (int)reader.TokenStartIndex;
        if (reader.TokenType is JsonTokenType.StartObject or JsonTokenType.StartArray)
        {
            reader.Skip();
        }
        return (start, (int)reader.BytesConsumed - start);
    }
}

/// <summary>A world position in metres, in double precision like the engine keeps them.</summary>
public readonly record struct WorldPosition(double X, double Y, double Z);

/// <summary>The one argument buffer and its writer (main thread only).</summary>
internal static class FastCalls
{
    private static readonly ArrayBufferWriter<byte> s_buffer = new(4096);
    private static readonly Utf8JsonWriter s_writer = new(s_buffer, new JsonWriterOptions { SkipValidation = false });
    private static bool s_open;

    // Bumped as arguments open and close, so old ones refuse to write.
    internal static int Version { get; private set; }

    // Bumped by each call, so a reply read after the next call is refused.
    internal static int Calls { get; set; }

    internal static ReadOnlySpan<byte> Written => s_buffer.WrittenSpan;

    internal static CommandArgs Open()
    {
        if (s_open)
        {
            throw new InvalidOperationException("command arguments are already open: dispose those first (one at a time)");
        }
        s_open = true;
        ++Version;
        s_buffer.ResetWrittenCount();
        s_writer.Reset(s_buffer);
        return new CommandArgs(s_writer, Version);
    }

    internal static void Close()
    {
        s_open = false;
        ++Version;
    }

    internal static void Finite(double value)
    {
        if (!double.IsFinite(value))
        {
            throw new ArgumentException("command arguments cannot hold NaN or infinity (JSON has no such numbers)");
        }
    }
}
