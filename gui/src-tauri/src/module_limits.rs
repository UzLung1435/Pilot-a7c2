use serde_json::{Map, Value};

pub(crate) const PILOT_MODULE_MAX_BYTES: u64 = 2 * 1024 * 1024;
const TOTAL_MAX: u64 = 8 * 1024 * 1024;

pub(crate) fn valid_name(name: &str) -> bool {
    (4..=64).contains(&name.len())
        && name.ends_with(".so")
        && !name.starts_with('.')
        && !name.contains("..")
        && name
            .bytes()
            .all(|b| b.is_ascii_alphanumeric() || b"._-".contains(&b))
}

pub(crate) fn parse_manifest(text: &str) -> Result<Map<String, Value>, String> {
    let root: Value =
        serde_json::from_str(text).map_err(|e| format!("解析 modules.json 失败: {e}"))?;
    if root.as_object().map(Map::len) != Some(1) {
        return Err("modules.json 应只包含 modules 字段".into());
    }
    let mut mods = Map::new();
    match root.get("modules") {
        Some(Value::Object(entries)) => {
            for (name, enabled) in entries {
                if !valid_name(name) || !enabled.is_boolean() {
                    return Err(format!("无效模块配置: {name}"));
                }
                mods.insert(name.clone(), enabled.clone());
            }
        }
        Some(Value::Array(names)) => {
            for value in names {
                let (name, enabled) = match value {
                    Value::Object(entry) => {
                        if entry.keys().any(|k| k != "name" && k != "enabled") {
                            return Err("Invalid module entry".into());
                        }
                        let enabled = match entry.get("enabled") {
                            Some(Value::Bool(value)) => *value,
                            None => true,
                            _ => return Err("Invalid enabled value".into()),
                        };
                        (entry.get("name").and_then(Value::as_str), enabled)
                    }
                    _ => (value.as_str(), true),
                };
                let name = name.filter(|n| valid_name(n)).ok_or("无效模块名称")?;
                if mods.insert(name.to_owned(), Value::Bool(enabled)).is_some() {
                    return Err(format!("模块重复: {name}"));
                }
            }
        }
        _ => return Err("modules.json 格式错误".into()),
    }
    Ok(mods)
}

pub(crate) fn prepare_manifest(
    mods: &Map<String, Value>,
    incoming: Option<(&str, u64)>,
    mut size: impl FnMut(&str) -> Result<u64, String>,
) -> Result<String, String> {
    if mods.len() > 64 || mods.values().filter(|v| v.as_bool() == Some(true)).count() > 32 {
        return Err("最多安装 64 个模块，同时启用 32 个".into());
    }
    let mut total = 0;
    for (name, enabled) in mods {
        if !valid_name(name) || !enabled.is_boolean() {
            return Err(format!("无效模块配置: {name}"));
        }
        if enabled.as_bool() != Some(true) {
            continue;
        }
        let bytes = match incoming {
            Some((target, len)) if target == name => len,
            _ => size(name)?,
        };
        if bytes == 0 || bytes > PILOT_MODULE_MAX_BYTES {
            return Err(format!("模块 {name} 为空或超过 2 MiB"));
        }
        total += bytes;
        if total > TOTAL_MAX {
            return Err(format!("启用模块合计 {total} 字节，超过 8 MiB"));
        }
    }
    let mut content = serde_json::to_string_pretty(&serde_json::json!({"modules":mods}))
        .map_err(|e| e.to_string())?;
    content.push('\n');
    if content.len() > 8191 {
        return Err("modules.json 超过 8191 字节".into());
    }
    Ok(content)
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn replacement_budget_and_names() {
        let mods = parse_manifest(r#"{"modules":["a.so","b.so","c.so","d.so","e.so"]}"#).unwrap();
        let legacy =
            parse_manifest(r#"{"modules":[{"name":"a.so","enabled":false},"b.so"]}"#).unwrap();
        assert_eq!(legacy["a.so"], false);
        let check = |len| {
            prepare_manifest(&mods, Some(("e.so", len)), |n| {
                assert_ne!(n, "e.so");
                Ok(if n == "d.so" {
                    PILOT_MODULE_MAX_BYTES - 1
                } else {
                    PILOT_MODULE_MAX_BYTES
                })
            })
        };
        assert!(check(1).is_ok());
        assert!(check(2).is_err());
        assert!(prepare_manifest(&mods, None, |_| Err("I/O".into())).is_err());
        for name in ["a b.so", "测试.so", "x(1).so", ".a.so", "a..b.so"] {
            assert!(!valid_name(name));
        }
        assert!(valid_name(&format!("{}.so", "a".repeat(61))));
        assert!(parse_manifest(r#"{"modules":{"a.so":1}}"#).is_err());
    }
}
