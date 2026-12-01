"""The public ABI and wire contract must match the production implementation."""
import json
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[2]

class ContractTests(unittest.TestCase):
    def test_capabilities_declare_supported_levels(self):
        spec = json.loads((ROOT / "contracts/abi-v1.json").read_bytes())
        items = list(spec["imports"])
        for group in ("events", "input_masks", "permissions"):
            items.extend(spec[group].values())
        for item in items:
            self.assertGreaterEqual(item["since_level"], 1)
            self.assertLessEqual(item["since_level"], spec["api_level"])

    def test_bounded_haptic_contract(self):
        spec=json.loads((ROOT/'contracts/abi-v1.json').read_text(encoding='utf-8'))
        self.assertIn({'name':'haptic_pulse','signature':'(ii)i','permission':32,'since_level':1},spec['imports'])
        self.assertIn({'name':'haptic_stop','signature':'()i','permission':32,'since_level':1},spec['imports'])
        self.assertEqual(spec['haptic']['max_duration_ms'],2000)
        self.assertEqual(spec['haptic']['stages'],['init','event','render'])

    def test_microphone_abi(self):
        spec = json.loads((ROOT / 'contracts/abi-v1.json').read_bytes())
        self.assertEqual(spec['permissions'].get('MIC'), {'value': 64, 'since_level': 3})
        self.assertEqual(spec['events']['TINYRT_EV_MIC_LEVEL']['value'], 9)
        imports = [i for i in spec['imports'] if i['name'].startswith('mic_')]
        self.assertEqual([i['name'] for i in imports], ['mic_close', 'mic_features', 'mic_gain', 'mic_open', 'mic_read'])
        self.assertTrue(all(i['permission'] == 64 and i['since_level'] == 3 for i in imports))

    def test_bounded_audio_contract(self):
        spec=json.loads((ROOT/'contracts/abi-v1.json').read_text(encoding='utf-8'))
        self.assertIn({'name':'audio_play','signature':'(iii)i','permission':16,'since_level':1},spec['imports'])
        self.assertEqual(spec['audio']['max_bytes'],32000)
        self.assertEqual(spec['audio']['sample_rate'],16000)
        self.assertEqual(spec['audio']['stages'],['init','event','render'])

    def test_authoritative_contract_is_present(self):
        self.assertTrue((ROOT / "contracts/abi-v1.json").is_file(), "core must own ABI v1 contract")

    def test_native_signatures_permissions_and_exports(self):
        path = ROOT / "contracts/abi-v1.json"
        self.assertTrue(path.is_file(), "core must own ABI v1 contract")
        spec = json.loads(path.read_text(encoding="utf-8"))
        source = (ROOT / "runtime/wasm/tinyrt_runtime.c").read_text(encoding="utf-8")
        natives = re.findall(r'\{ "(\w+)", \(void \*\)\w+, "([()i]+)", NULL \}', source)
        self.assertEqual(natives, [(x["name"], x["signature"]) for x in spec["imports"]])
        permissions = re.search(r'required_permission\[\] = \{([^}]+)', source).group(1)
        self.assertEqual([int(x.strip()) for x in permissions.split(",")], [x["permission"] for x in spec["imports"]])
        levels = re.search(r'since_level\[\] = \{([^}]+)', source).group(1)
        self.assertEqual([int(x) for x in levels.split(",")], [x["since_level"] for x in spec["imports"]])
        native_arity = re.search(r'arity\[\] = \{([^}]+)', source).group(1)
        self.assertEqual([int(x.strip()) for x in native_arity.split(",")], [x["signature"].split(")")[0].count("i") for x in spec["imports"]])
        exports = re.search(r'exports\[\] = \{([^}]+)', source).group(1)
        self.assertEqual(re.findall(r'"(\w+)"', exports), [x["name"] for x in spec["exports"]])
        export_arity = re.search(r'export_arity\[\] = \{([^}]+)', source).group(1)
        self.assertEqual([int(x.strip()) for x in export_arity.split(",")], [x["arity"] for x in spec["exports"]])
        header = (ROOT / "contracts/guest-v1.h").read_text(encoding="utf-8")
        self.assertEqual(re.findall(r'TINYRT_IMPORT\((\w+)\) (?:int32_t|uint32_t)', header), [x["name"] for x in spec["imports"]])
        prototypes = re.findall(r'TINYRT_IMPORT\((\w+)\) (?:int32_t|uint32_t) \w+\(([^;]*)\);', header)
        for (name, args), expected in zip(prototypes, spec["imports"]):
            arity = 0 if args.strip() == "void" else args.count(",") + 1
            self.assertEqual(arity, expected["signature"].split(")")[0].count("i"), name)
        for name, value in spec["events"].items():
            self.assertRegex(header, r"#define " + name + " " + str(value["value"]) + r"\b")
        self.assertEqual([x["name"] for x in spec["exports"] if x.get("optional")], ["tinyrt_stop"])
        for item in spec["exports"]:
            declaration = re.search(r'int32_t ' + item["name"] + r'\(([^;]*)\);', header)
            self.assertIsNotNone(declaration, item["name"])
            args = declaration.group(1)
            self.assertEqual(0 if args.strip() == "void" else args.count(",") + 1, item["arity"])

    def test_wire_constants_match_c_headers(self):
        path = ROOT / "contracts/wire-v1.json"
        self.assertTrue(path.is_file(), "core must own package/protocol contract")
        spec = json.loads(path.read_text(encoding="utf-8"))
        for relative, values in spec["headers"].items():
            source = (ROOT / relative).read_text(encoding="utf-8")
            for name, expected in values.items():
                found = re.search(r"#define " + name + r" (?:UINT32_C\()?((?:0x)?[0-9A-Fa-f]+)[uU]?", source)
                self.assertIsNotNone(found, name)
                self.assertEqual(int(found.group(1), 0), expected, name)

    def test_device_info_schema_and_response_bound(self):
        spec = json.loads((ROOT / "contracts/wire-v1.json").read_text(encoding="utf-8"))
        info = spec["management"]["device_info"]
        self.assertEqual(spec["headers"]["protocol/tinyrt_transport.h"]["TINYRT_OP_GET_DEVICE_INFO"], 30)
        self.assertEqual((info["opcode"], info["request_size"], info["request"],
                          info["schema_version"], info["response_encoding"]),
                         (30, 0, "empty", 1, "UTF-8 JSON object"))
        self.assertEqual(info["response_max_bytes"], 254)
        self.assertEqual(info["response_max_bytes"] + 2, spec["management"]["max_message"])
        fields = info["response"]
        self.assertEqual(set(fields), {"schema", "abi", "api_level", "perm", "firmware", "tinyrt", "sdk", "esp_idf", "lvgl", "build", "transports"})
        self.assertEqual(fields["schema"], {"type": "integer", "value": 1})
        for name in ("firmware", "tinyrt", "sdk", "esp_idf", "lvgl", "build"):
            self.assertEqual(fields[name]["type"], "string", name)
        self.assertEqual(fields["build"]["pattern"], "^[0-9a-f]{16}$")
        self.assertEqual(fields["transports"], {"type": "array", "items_type": "string", "value": ["ble", "usb"]})
        self.assertEqual(info["old_host"]["response"], "nonzero management status; no device-info JSON")
        self.assertEqual(info["old_host"]["client_behavior"], "RemoteError; no fabricated versions or automatic upgrade")

    def test_paging_and_extent_contract_bounds(self):
        spec = json.loads((ROOT / "contracts/wire-v1.json").read_text(encoding="utf-8"))
        store = spec["store"]
        self.assertEqual((store["magic"], store["format_version"], store["record_size"],
                          store["record_package_offset"]), ("TRDIR001", 1, 80, 36))
        limits = spec["headers"]["runtime/include/tinyrt_store.h"]
        self.assertEqual(limits["TINYRT_STORE_SIZE"], 0x4e0000)
        # 单包上限由宿主 store 大小推导，不是独立常量。
        self.assertNotIn("TINYRT_STORE_MAX_PACKAGE_SIZE", limits)
        header = (ROOT / "runtime/include/tinyrt_store.h").read_text(encoding="utf-8")
        self.assertIn("#define TINYRT_STORE_MAX_PACKAGE_SIZE ((uint32_t)(TINYRT_STORE_SIZE) - 2u * TINYRT_STORE_SECTOR_SIZE)", header)
        self.assertEqual(limits["TINYRT_STORE_MAX_APPS"], 16)
        self.assertLessEqual(32 + 16 * store["record_size"], 4088)
        page = spec["management"]["paged_list"]
        self.assertEqual(page["request_size"], 10)
        self.assertEqual(page["request"], {
            "kind": {"offset": 0, "type": "u8", "values": {"healthy": 0, "quarantined": 1}},
            "offset": {"offset": 1, "type": "u8"},
            "generation": {"offset": 2, "type": "u64le"},
        })
        self.assertEqual(page["response_header_size"], 11)
        self.assertEqual(page["response"], {
            "generation": {"offset": 0, "type": "u64le"},
            "total": {"offset": 8, "type": "u8"},
            "offset": {"offset": 9, "type": "u8"},
            "count": {"offset": 10, "type": "u8"},
            "records": {"offset": 11, "record_size": 72, "max_count": 3},
        })
        self.assertLessEqual(10 + 11 + 3 * 72, spec["management"]["max_message"])
        self.assertGreater(10 + 11 + 4 * 72, spec["management"]["max_message"])
        self.assertEqual(spec["management"]["legacy_list"]["max_records"], 2)

    def test_storage_and_metadata_layouts(self):
        spec = json.loads((ROOT / "contracts/wire-v1.json").read_text(encoding="utf-8"))
        storage=spec["management"]["storage"]
        self.assertEqual((storage["opcode"],storage["request_size"],storage["response_size"],storage["schema_version"]),(25,0,92,1))
        self.assertEqual(storage["flags"],{"ram_valid":1})
        self.assertEqual(storage["reserved_value"],0)
        fields=storage["response"]
        expected=(('schema',0,2),('flags',2,2),('generation',4,8),('package_total_bytes',12,4),
          ('data_bytes',16,4),('package_bytes',20,4),('allocated_bytes',24,4),('free_bytes',28,4),
          ('largest_free_bytes',32,4),('max_package_size',36,4),('max_apps',40,2),('installed_count',42,2),
          ('quarantined_count',44,2),('reserved',46,2),('app_data_total_bytes',48,4),
          ('internal_ram_total_bytes',52,4),('internal_ram_free_bytes',56,4),('internal_ram_largest_free_bytes',60,4),
          ('external_ram_total_bytes',64,4),('external_ram_free_bytes',68,4),('external_ram_largest_free_bytes',72,4),
          ('runtime_heap_limit',76,4),('runtime_heap_used',80,4),('runtime_heap_peak',84,4),('shared_assets_total_bytes',88,4))
        self.assertEqual(set(fields),{name for name,_,_ in expected})
        for name,offset,size in expected:
            self.assertEqual(fields[name],{'offset':offset,'type':f'u{size*8}le'})
        info=spec['management']['app_info']
        self.assertEqual((info['opcode'],info['request_size'],info['response_size']),(26,70,248))
        self.assertEqual(info['response']['app'],{'offset':8,'type':'info72'})
        self.assertEqual(info['response']['title'],{'offset':80,'type':'utf8[64]'})
        for i,name in enumerate(('key_id','abi_version','permissions','memory_pages','instruction_budget','wasm_size','assets_size')):
            self.assertEqual(info['response'][name],{'offset':144+4*i,'type':'u32le'})
        self.assertLessEqual(2+info['response_size'],256)

if __name__ == "__main__":
    unittest.main()
