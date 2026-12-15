using System;
using System.Collections;
using System.Collections.Generic;
using System.Numerics;
using System.Reflection;
using System.Text;

namespace Giant;

/// <summary>
/// What a reload keeping state carries from the old scripts to the new ones:
/// each script's instance fields, by class and field name, for values of
/// plain kinds only (numbers, text, vectors, times, and arrays, lists, sets
/// and dictionaries of those; enums by name). A value of a kind the script's
/// own assembly made (its classes, structs, delegates) is not carried: it
/// would keep the old assembly loaded. Made once per reload; never per frame.
/// </summary>
internal sealed class CarriedState
{
    // (An enum value from the old build: matched to the new build's enum by name.)
    private sealed record EnumValue(string Name);

    private readonly Dictionary<string, List<(string Field, object? Value)>> _byClass = new();
    private readonly HashSet<string> _keptClasses = new();
    private readonly HashSet<Script> _kept = new(ReferenceEqualityComparer.Instance);
    private readonly List<string> _notCarried = new();
    private int _fields;

    /// <summary>One line for the log: what was kept and what starts fresh.</summary>
    public string Summary
    {
        get
        {
            var text = new StringBuilder();
            text.Append("reloaded keeping state: ").Append(_kept.Count).Append(" script(s), ").Append(_fields).Append(" field(s) kept");
            if (_notCarried.Count > 0)
            {
                text.Append("; started fresh: ").Append(string.Join(", ", _notCarried));
            }
            return text.ToString();
        }
    }

    /// <summary>True for a script (old or new) whose class carries its state over.</summary>
    public bool Kept(Script script) =>
        _kept.Contains(script) || _keptClasses.Contains(script.GetType().FullName ?? "");

    /// <summary>Reads the old scripts' fields, for the classes the new build has too.</summary>
    public static CarriedState Capture(ScriptSet old, ScriptSet fresh)
    {
        var carried = new CarriedState();
        var freshClasses = new HashSet<string>();
        foreach (Script script in fresh.Scripts)
        {
            Type type = script.GetType();
            if (type.GetCustomAttribute<FreshOnReloadAttribute>() == null)
            {
                freshClasses.Add(type.FullName ?? "");
            }
        }
        foreach (Script script in old.Scripts)
        {
            Type type = script.GetType();
            string name = type.FullName ?? "";
            if (!freshClasses.Contains(name) || type.GetCustomAttribute<FreshOnReloadAttribute>() != null || old.NeverStarted(script))
            {
                continue; // (one whose OnStart threw starts again: OnStart, with the new build's fields)
            }
            carried._keptClasses.Add(name);
            var fields = new List<(string, object?)>();
            Assembly scripts = type.Assembly;
            foreach (FieldInfo field in Fields(type))
            {
                if (Fresh(field))
                {
                    continue;
                }
                object? value = field.GetValue(script);
                if (value is Enum e)
                {
                    fields.Add((Key(field), new EnumValue(e.ToString())));
                }
                else if (value == null || (Plain(value.GetType(), scripts, 0) && OnlyKnownComparers(value, 0)))
                {
                    fields.Add((Key(field), value));
                }
                else
                {
                    carried._notCarried.Add($"{type.Name}.{Shown(field)} ({value.GetType().Name})");
                }
            }
            carried._byClass[name] = fields;
        }
        return carried;
    }

    /// <summary>Writes the carried fields into the new scripts of the same classes.</summary>
    public void Restore(ScriptSet fresh)
    {
        foreach (Script script in fresh.Scripts)
        {
            Type type = script.GetType();
            if (!_byClass.TryGetValue(type.FullName ?? "", out List<(string Field, object? Value)>? saved))
            {
                continue;
            }
            _kept.Add(script);
            var fields = new Dictionary<string, FieldInfo>();
            foreach (FieldInfo field in Fields(type))
            {
                if (!Fresh(field))
                {
                    fields[Key(field)] = field;
                }
            }
            foreach ((string key, object? value) in saved)
            {
                if (!fields.TryGetValue(key, out FieldInfo? field))
                {
                    continue; // (gone from the new build)
                }
                if (Fits(field.FieldType, value, out object? converted))
                {
                    field.SetValue(script, converted);
                    ++_fields;
                }
                else
                {
                    _notCarried.Add($"{type.Name}.{Shown(field)} (its type changed)");
                }
            }
        }
    }

    // Instance fields of the class and its own bases (not Script's), declared at each level.
    private static IEnumerable<FieldInfo> Fields(Type type)
    {
        for (Type? t = type; t != null && t != typeof(Script) && t != typeof(object); t = t.BaseType)
        {
            foreach (FieldInfo field in t.GetFields(BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.DeclaredOnly))
            {
                yield return field;
            }
        }
    }

    private static string Key(FieldInfo field) => (field.DeclaringType?.FullName ?? "") + "::" + field.Name;

    // An auto-property's field is shown (and marked) by its property's name.
    private static string Shown(FieldInfo field) =>
        field.Name.StartsWith('<') && field.Name.EndsWith(">k__BackingField", StringComparison.Ordinal)
            ? field.Name[1..field.Name.IndexOf('>')]
            : field.Name;

    private static bool Fresh(FieldInfo field)
    {
        if (field.GetCustomAttribute<FreshOnReloadAttribute>() != null)
        {
            return true;
        }
        string shown = Shown(field);
        if (shown == field.Name)
        {
            return false;
        }
        PropertyInfo? property = field.DeclaringType?.GetProperty(shown, BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.DeclaredOnly);
        return property?.GetCustomAttribute<FreshOnReloadAttribute>() != null;
    }

    // Whether the new field can take the value (an enum by its name in the new build's enum).
    private static bool Fits(Type target, object? value, out object? converted)
    {
        converted = value;
        if (value is EnumValue e)
        {
            Type? enumType = target.IsEnum ? target : Nullable.GetUnderlyingType(target) is { IsEnum: true } inner ? inner : null;
            if (enumType == null)
            {
                return false;
            }
            if (Enum.TryParse(enumType, e.Name, false, out object? parsed))
            {
                converted = parsed;
                return true;
            }
            return false; // (a name the new enum no longer has: its default stands)
        }
        if (value == null)
        {
            return !target.IsValueType || Nullable.GetUnderlyingType(target) != null;
        }
        return target.IsAssignableFrom(value.GetType());
    }

    // Sets and dictionaries (at any depth) compare with the framework's own comparers only: any other
    // (the script's class, or one EqualityComparer.Create made round its lambdas) would keep the old build loaded.
    private static bool OnlyKnownComparers(object value, int depth)
    {
        if (depth > 4)
        {
            return false;
        }
        Type type = value.GetType();
        Type[] arguments = type.IsGenericType ? type.GetGenericArguments() : Type.EmptyTypes;
        if (type.IsGenericType &&
            (type.GetGenericTypeDefinition() == typeof(HashSet<>) || type.GetGenericTypeDefinition() == typeof(Dictionary<,>)))
        {
            object? comparer = type.GetProperty("Comparer", BindingFlags.Instance | BindingFlags.Public)?.GetValue(value);
            if (!KnownComparer(comparer, arguments[0]))
            {
                return false;
            }
        }
        // (Inner collections are looked into; plain values need no look.)
        Type? element = type.IsArray ? type.GetElementType() : null;
        bool nested = element != null ? !element.IsValueType && element != typeof(string) : Array.Exists(arguments, a => !a.IsValueType && a != typeof(string));
        if (!nested)
        {
            return true;
        }
        IEnumerable items = value is IDictionary dictionary ? Both(dictionary) : (IEnumerable)value;
        foreach (object? item in items)
        {
            if (item != null && !OnlyKnownComparers(item, depth + 1))
            {
                return false;
            }
        }
        return true;
    }

    private static IEnumerable Both(IDictionary dictionary)
    {
        foreach (object key in dictionary.Keys)
        {
            yield return key;
        }
        foreach (object? item in dictionary.Values)
        {
            yield return item;
        }
    }

    private static bool KnownComparer(object? comparer, Type key)
    {
        if (comparer == null)
        {
            return true;
        }
        object? standard = typeof(EqualityComparer<>).MakeGenericType(key).GetProperty("Default")?.GetValue(null);
        return ReferenceEquals(comparer, standard) || ReferenceEquals(comparer, StringComparer.Ordinal) ||
               ReferenceEquals(comparer, StringComparer.OrdinalIgnoreCase) || ReferenceEquals(comparer, StringComparer.InvariantCulture) ||
               ReferenceEquals(comparer, StringComparer.InvariantCultureIgnoreCase);
    }

    // Kinds that hold nothing of the script assembly, so carrying them keeps none of it loaded.
    private static bool Plain(Type type, Assembly scripts, int depth)
    {
        if (depth > 4 || type.Assembly == scripts || typeof(Delegate).IsAssignableFrom(type))
        {
            return false;
        }
        if (type.IsPrimitive || type == typeof(string) || type == typeof(decimal) || type == typeof(DateTime) ||
            type == typeof(DateTimeOffset) || type == typeof(TimeSpan) || type == typeof(Guid) || type == typeof(Half) ||
            type == typeof(Vector2) || type == typeof(Vector3) || type == typeof(Vector4) || type == typeof(Quaternion) ||
            type == typeof(Matrix3x2) || type == typeof(Matrix4x4) || type == typeof(Plane) || type == typeof(WorldPosition))
        {
            return true;
        }
        if (type.IsEnum)
        {
            return false; // (inside a list: its type is the old build's; only fields of an enum are matched by name)
        }
        if (type.IsArray)
        {
            return type.GetArrayRank() == 1 && Plain(type.GetElementType()!, scripts, depth + 1);
        }
        if (Nullable.GetUnderlyingType(type) is Type inner)
        {
            return Plain(inner, scripts, depth + 1);
        }
        if (type.IsGenericType)
        {
            Type open = type.GetGenericTypeDefinition();
            if (open == typeof(List<>) || open == typeof(HashSet<>) || open == typeof(Dictionary<,>) || open == typeof(Queue<>) ||
                open == typeof(Stack<>))
            {
                foreach (Type argument in type.GetGenericArguments())
                {
                    if (!Plain(argument, scripts, depth + 1))
                    {
                        return false;
                    }
                }
                return true;
            }
        }
        return false;
    }
}
