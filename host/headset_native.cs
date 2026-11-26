// Windows Core Audio and PnP adapters for headset.ps1. Never open a capture stream.
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.RegularExpressions;

public sealed class BuddyHeadsetAudio : IDisposable {
    [StructLayout(LayoutKind.Sequential)]
    struct Key { public Guid Fmt; public uint Id; public Key(string fmt, uint id) { Fmt = new Guid(fmt); Id = id; } }
    [StructLayout(LayoutKind.Explicit, Size = 24)]
    struct Variant {
        [FieldOffset(0)] public ushort Type;
        [FieldOffset(8)] public IntPtr Pointer;
        [FieldOffset(8)] public uint UInt;
    }
    static Key ContainerKey = new Key("8c7ed206-3f8a-4827-b3ab-ae9e1faefc6c", 2);
    static Key FactorKey = new Key("1da5d803-d492-4edd-8c23-e0c0ffee7f0e", 0);
    // Bluetooth driver property; not exposed for every device or profile.
    static Key BluetoothBatteryKey = new Key("104ea319-6ee2-4701-bd47-8ddbf425bbe5", 2);
    static Guid MeterId = new Guid("c02216f6-8c67-4b5b-9d00-d008e73e0064");

    [ComImport, Guid("a95664d2-9614-4f35-a746-de8db63617e6"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface Enumerator {
        [PreserveSig] int EnumAudioEndpoints(int flow, uint state, out Collection result);
        [PreserveSig] int GetDefaultAudioEndpoint(int flow, int role, out Device result);
        [PreserveSig] int GetDevice([MarshalAs(UnmanagedType.LPWStr)] string id, out Device result);
    }
    [ComImport, Guid("0bd7a1be-7a1a-44db-8397-cc5392387b5e"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface Collection {
        [PreserveSig] int GetCount(out uint count);
        [PreserveSig] int Item(uint i, out Device device);
    }
    [ComImport, Guid("d666063f-1587-4e43-81f1-b948e807363f"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface Device {
        [PreserveSig] int Activate(ref Guid iid, uint context, IntPtr parameters, [MarshalAs(UnmanagedType.IUnknown)] out object result);
        [PreserveSig] int OpenPropertyStore(uint mode, out Store store);
        [PreserveSig] int GetId([MarshalAs(UnmanagedType.LPWStr)] out string id);
        [PreserveSig] int GetState(out uint state);
    }
    [ComImport, Guid("886d8eeb-8cf2-4446-8d02-cdba1dbdcf99"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface Store {
        [PreserveSig] int GetCount(out uint count);
        [PreserveSig] int GetAt(uint index, out Key key);
        [PreserveSig] int GetValue(ref Key key, out Variant value);
    }
    [ComImport, Guid("c02216f6-8c67-4b5b-9d00-d008e73e0064"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface Meter { [PreserveSig] int GetPeakValue(out float peak); }

    [DllImport("ole32.dll")] static extern int PropVariantClear(ref Variant value);
    [DllImport("cfgmgr32.dll", CharSet = CharSet.Unicode, ExactSpelling = true)]
    static extern uint CM_Get_Device_ID_List_SizeW(out uint chars, string filter, uint flags);
    [DllImport("cfgmgr32.dll", CharSet = CharSet.Unicode, ExactSpelling = true)]
    static extern uint CM_Get_Device_ID_ListW(string filter, [Out] char[] data, uint chars, uint flags);
    [DllImport("cfgmgr32.dll", CharSet = CharSet.Unicode, ExactSpelling = true)]
    static extern uint CM_Locate_DevNodeW(out uint node, string id, uint flags);
    [DllImport("cfgmgr32.dll", CharSet = CharSet.Unicode, ExactSpelling = true)]
    static extern uint CM_Get_DevNode_PropertyW(uint node, ref Key key, out uint type, out Guid value, ref uint bytes, uint flags);
    [DllImport("cfgmgr32.dll", EntryPoint = "CM_Get_DevNode_PropertyW", ExactSpelling = true)]
    static extern uint ReadByteProperty(uint node, ref Key key, out uint type, out byte value, ref uint bytes, uint flags);

    public sealed class Endpoint {
        public string Id;
        public Guid Container;
        public bool IsDefault, IsHeadphone;
    }
    readonly Enumerator enumerator;
    Meter meter;
    Device opened;
    string openedId;
    const uint Active = 1;

    public BuddyHeadsetAudio() {
        enumerator = (Enumerator)Activator.CreateInstance(Type.GetTypeFromCLSID(new Guid("bcde0395-e52f-467c-8e3d-c4579291692e")));
    }
    static void Release(object o) { if (o != null) Marshal.ReleaseComObject(o); }

    static Guid ReadContainer(Store store) {
        Variant v;
        if (store.GetValue(ref ContainerKey, out v) < 0) return Guid.Empty;
        try {
            return v.Type == 72 && v.Pointer != IntPtr.Zero ? (Guid)Marshal.PtrToStructure(v.Pointer, typeof(Guid)) : Guid.Empty;
        } finally { PropVariantClear(ref v); }
    }
    static bool ReadHeadphone(Store store) {
        Variant v;
        if (store.GetValue(ref FactorKey, out v) < 0) return false;
        try { return v.Type == 19 && (v.UInt == 3 || v.UInt == 5); }
        finally { PropVariantClear(ref v); }
    }
    public List<Endpoint> Endpoints() {
        // eRender, eMultimedia. A different default must never become our meter.
        string defaultId = null;
        Device d;
        if (enumerator.GetDefaultAudioEndpoint(0, 1, out d) >= 0) {
            try { d.GetId(out defaultId); } finally { Release(d); }
        }
        Collection list;
        Marshal.ThrowExceptionForHR(enumerator.EnumAudioEndpoints(0, Active, out list));
        var result = new List<Endpoint>();
        try {
            uint count;
            Marshal.ThrowExceptionForHR(list.GetCount(out count));
            for (uint i = 0; i < count; ++i) {
                if (list.Item(i, out d) < 0) continue;
                try {
                    string id;
                    Store props;
                    if (d.GetId(out id) < 0 || d.OpenPropertyStore(0, out props) < 0) continue;
                    try {
                        Guid container = ReadContainer(props);
                        if (container == Guid.Empty) container = NodeContainer(@"SWD\MMDEVAPI\" + id);
                        if (container != Guid.Empty) result.Add(new Endpoint {
                            Id = id, Container = container, IsDefault = id == defaultId, IsHeadphone = ReadHeadphone(props)
                        });
                    } finally { Release(props); }
                } finally { Release(d); }
            }
        } finally { Release(list); }
        return result;
    }

    static Guid NodeContainer(string id) {
        uint node, type, bytes = 16;
        Guid container;
        if (CM_Locate_DevNodeW(out node, id, 0) != 0 ||
            CM_Get_DevNode_PropertyW(node, ref ContainerKey, out type, out container, ref bytes, 0) != 0 ||
            type != 13 || bytes != 16) return Guid.Empty;
        return container;
    }

    static IEnumerable<string> PresentBluetoothNodes(params string[] buses) {
        foreach (string bus in buses) {
            const uint flags = 0x101; // ENUMERATOR | PRESENT
            uint size;
            if (CM_Get_Device_ID_List_SizeW(out size, bus, flags) != 0 || size <= 1 || size > 1000000) continue;
            var data = new char[size];
            if (CM_Get_Device_ID_ListW(bus, data, size, flags) != 0) continue;
            foreach (string id in new string(data).Split('\0')) {
                if (id.Length != 0) yield return id;
            }
        }
    }

    // AEP container IDs need not share the PnP ID namespace. Resolve the exact
    // Bluetooth address against present device nodes, not a fuzzy friendly name.
    public static Dictionary<string, HashSet<Guid>> BluetoothContainers() {
        var result = new Dictionary<string, HashSet<Guid>>(StringComparer.OrdinalIgnoreCase);
        foreach (string id in PresentBluetoothNodes("BTHENUM", "BTHLE")) {
            Match match = Regex.Match(id, @"^[^\\]+\\DEV_([a-f0-9]{12})(?=\\|$)", RegexOptions.IgnoreCase);
            if (!match.Success) continue;
            Guid container = NodeContainer(id);
            if (container == Guid.Empty) continue;
            string address = match.Groups[1].Value;
            HashSet<Guid> containers;
            if (!result.TryGetValue(address, out containers)) result[address] = containers = new HashSet<Guid>();
            containers.Add(container);
        }
        return result;
    }

    public static int ReadBluetoothBattery(string address, Guid container) {
        // A service child may carry the property instead of its DEV_... node.
        Regex addressToken = Regex.IsMatch(address ?? "", "^[0-9a-f]{12}$", RegexOptions.IgnoreCase)
            ? new Regex("(?<![a-f0-9])" + address + "(?![a-f0-9])", RegexOptions.IgnoreCase) : null;
        if (addressToken == null && container == Guid.Empty) return -1;
        int addressValue = -1, containerValue = -1;
        bool containerConflict = false;
        foreach (string id in PresentBluetoothNodes("BTHENUM", "BTHLE", "BTHLEDEVICE")) {
            bool exact = addressToken != null && addressToken.IsMatch(id);
            if (!exact && (container == Guid.Empty || NodeContainer(id) != container)) continue;
            uint node, type, size = 1;
            byte value;
            if (CM_Locate_DevNodeW(out node, id, 0) != 0 ||
                ReadByteProperty(node, ref BluetoothBatteryKey, out type, out value, ref size, 0) != 0 ||
                type != 3 || size != 1 || value > 100) continue;
            if (exact) {
                if (addressValue >= 0 && addressValue != value) return -1;
                addressValue = value;
            } else {
                if (containerValue >= 0 && containerValue != value) containerConflict = true;
                containerValue = value;
            }
        }
        return addressValue >= 0 ? addressValue : containerConflict ? -1 : containerValue;
    }

    void CloseMeter() {
        Release(meter); meter = null;
        Release(opened); opened = null;
        openedId = null;
    }
    public int Level(string id) {
        if (openedId != id) CloseMeter();
        if (String.IsNullOrEmpty(id)) return -1;
        if (meter == null) {
            object obj;
            if (enumerator.GetDevice(id, out opened) < 0 || opened.Activate(ref MeterId, 23, IntPtr.Zero, out obj) < 0) {
                CloseMeter(); return -1;
            }
            meter = (Meter)obj;
            openedId = id;
        }
        float peak;
        uint state;
        if (opened.GetState(out state) < 0 || state != Active || meter.GetPeakValue(out peak) < 0 ||
            Single.IsNaN(peak) || Single.IsInfinity(peak) || peak < 0 || peak > 1) {
            CloseMeter(); return -1;
        }
        // ~-50 dBFS noise floor; logarithmic 1..7 otherwise.
        if (peak < 0.003162278f) return 0;
        return Math.Min(7, 1 + (int)((20 * Math.Log10(peak) + 50) / 7.0));
    }
    public void Dispose() { CloseMeter(); Release(enumerator); }
}
