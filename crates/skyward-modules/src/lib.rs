use anyhow::{anyhow, bail, Context, Result};
use std::collections::{BTreeMap, BTreeSet};
use std::fs;
use std::path::{Component, Path, PathBuf};

pub mod modprobe;

/// Where a module source's files are in the recovery: the vendor_boot
/// ramdisk's modules under /lib/modules, the vendor_dlkm and vendor
/// partitions where they are mounted, and the kernel's own modules in
/// system_dlkm, which it also keeps in one folder.
///
/// A system_dlkm can keep modules under the running kernel's release,
/// under flatten/, or directly in lib/modules.
pub fn source_dir(source: &str) -> Result<PathBuf> {
    Ok(match source {
        "vendor_boot" => PathBuf::from("/lib/modules"),
        "vendor_dlkm" => PathBuf::from("/vendor_dlkm/lib/modules"),
        "vendor" => PathBuf::from("/vendor/lib/modules"),
        "system_dlkm" => {
            let base = Path::new("/system_dlkm/lib/modules");
            let release = fs::read_to_string("/proc/sys/kernel/osrelease").unwrap_or_default();
            system_modules(base, Path::new("/system_dlkm/flatten/lib/modules"), release.trim())
        }
        _ => bail!("unknown module source {source:?}"),
    })
}

fn system_modules(base: &Path, flat: &Path, release: &str) -> PathBuf {
    let versioned = base.join(release);
    if !release.is_empty() && versioned.join("modules.dep").is_file() {
        versioned
    } else if flat.is_dir() {
        flat.to_path_buf()
    } else {
        base.to_path_buf()
    }
}

/// Load `names` (module names without `.ko`) with their dependencies. Each
/// comes from the first of `dirs` that holds it, and its dependencies from
/// that directory's modules.dep; a module the kernel already has counts as
/// loaded. Returns the files loaded, dependencies first.
///
/// A dependency is looked for in every one of `dirs`, not only in the one
/// its module came from: a vendor driver asks for a kernel module the vendor
/// partition does not hold, as the OnePlus Pad 2 Pro's WLAN driver asks for
/// rfkill, which lives in system_dlkm while the driver lives in vendor_dlkm.
pub fn load(dirs: &[PathBuf], names: &[String]) -> Result<Vec<PathBuf>> {
    let paths = load_paths(dirs, names)?;
    for path in &paths {
        insmod(path, "")?;
    }
    Ok(paths)
}

fn load_paths(dirs: &[PathBuf], names: &[String]) -> Result<Vec<PathBuf>> {
    let graphs: Vec<_> = dirs.iter().map(parse_dep).collect();
    let find = |index: usize, file: &str| match &graphs[index] {
        Ok(graph) => graph.resolve_path(file),
        // An unindexed source can still hold a dependency of an indexed one.
        Err(_) => resolve_file(&dirs[index], file),
    };

    let mut paths = Vec::new();
    for name in names {
        let file = format!("{name}.ko");
        let (source, path) = (0..dirs.len())
            .find_map(|index| find(index, &file).map(|path| (index, path)))
            .ok_or_else(|| anyhow!("{file} is in none of {dirs:?}"))?;
        let graph = graphs[source].as_ref().map_err(|err| anyhow!("{err:#}"))?;
        for module in graph.load_order(std::slice::from_ref(&file)) {
            let resolved = if module == file {
                Some(path.clone())
            } else {
                find(source, &module)
                    .or_else(|| (0..dirs.len()).filter(|&index| index != source).find_map(|index| find(index, &module)))
            };
            paths.push(resolved.ok_or_else(|| {
                anyhow!("{module} is listed in {}/modules.dep but missing", dirs[source].display())
            })?);
        }
    }
    Ok(paths)
}

/// A `modules.dep` graph: each module file mapped to the module files it
/// depends on. Keys and values are reduced to bare file names so the graph is
/// independent of where the modules were sourced from (GKI devices keep them
/// in several places: vendor_boot ramdisk, vendor_dlkm, vendor).
#[derive(Debug, Default)]
pub struct ModuleGraph {
    pub base: PathBuf,
    pub deps: BTreeMap<String, Vec<String>>,
    files: BTreeMap<String, PathBuf>,
}

pub fn parse_dep(base: impl AsRef<Path>) -> Result<ModuleGraph> {
    let base = base.as_ref().to_path_buf();
    let dep_path = base.join("modules.dep");
    let text = fs::read_to_string(&dep_path)
        .with_context(|| format!("read {}", dep_path.display()))?;
    let mut deps = BTreeMap::new();
    let mut files = BTreeMap::new();
    for line in text.lines() {
        let line = line.trim();
        if line.is_empty() {
            continue;
        }
        let Some((lhs, rhs)) = line.split_once(':') else {
            continue;
        };
        let lhs = lhs.trim();
        let name = basename(lhs);
        let path = Path::new(lhs);
        let relative = path.strip_prefix(&base).unwrap_or(path);
        if relative.components().all(|part| matches!(part, Component::Normal(_) | Component::CurDir)) {
            files.insert(name.clone(), base.join(relative));
        }
        let ds = rhs.split_whitespace().map(basename).collect();
        deps.insert(name, ds);
    }
    Ok(ModuleGraph { base, deps, files })
}

fn basename(p: &str) -> String {
    Path::new(p)
        .file_name()
        .map(|s| s.to_string_lossy().into_owned())
        .unwrap_or_else(|| p.to_string())
}

impl ModuleGraph {
    /// Topologically ordered load list. With an empty `requested`, every module
    /// in the graph is scheduled; otherwise only the requested modules and
    /// their transitive dependencies, dependencies first.
    pub fn load_order(&self, requested: &[String]) -> Vec<String> {
        let mut order = Vec::new();
        let mut seen = BTreeSet::new();
        let list: Vec<String> = if requested.is_empty() {
            self.deps.keys().cloned().collect()
        } else {
            requested.to_vec()
        };
        for m in list {
            self.visit(&m, &mut seen, &mut order);
        }
        order
    }

    fn visit(&self, m: &str, seen: &mut BTreeSet<String>, order: &mut Vec<String>) {
        if !seen.insert(m.to_string()) {
            return;
        }
        if let Some(ds) = self.deps.get(m) {
            for d in ds {
                self.visit(d, seen, order);
            }
        }
        order.push(m.to_string());
    }

    pub fn resolve_path(&self, module: &str) -> Option<PathBuf> {
        self.files.get(module).filter(|path| path.is_file()).cloned()
            .or_else(|| resolve_file(&self.base, module))
    }
}

fn resolve_file(base: &Path, module: &str) -> Option<PathBuf> {
    let direct = base.join(module);
    if direct.is_file() {
        return Some(direct);
    }
    find_file(base, module)
}

fn find_file(dir: &Path, name: &str) -> Option<PathBuf> {
    let mut entries = fs::read_dir(dir).ok()?.flatten().collect::<Vec<_>>();
    entries.sort_unstable_by_key(|entry| entry.file_name());
    for e in entries {
        let path = e.path();
        // The kernel's module directories need not be walked through symlinks.
        if e.file_type().is_ok_and(|kind| kind.is_dir()) {
            if let Some(file) = find_file(&path, name) {
                return Some(file);
            }
        } else if e.file_name() == name && path.is_file() {
            return Some(path);
        }
    }
    None
}

/// Hand the open module `file` to the kernel with the settings `params`.
#[cfg(target_os = "android")]
fn finit_module(file: &fs::File, params: &str) -> std::io::Result<()> {
    use std::os::unix::io::AsRawFd;
    let params = std::ffi::CString::new(params).map_err(|e| std::io::Error::new(std::io::ErrorKind::InvalidInput, e))?;
    let rc = unsafe { libc::syscall(libc::SYS_finit_module, file.as_raw_fd(), params.as_ptr(), 0 as libc::c_int) };
    if rc != 0 {
        return Err(std::io::Error::last_os_error());
    }
    Ok(())
}

#[cfg(not(target_os = "android"))]
fn finit_module(_file: &fs::File, _params: &str) -> std::io::Result<()> {
    Err(std::io::Error::new(std::io::ErrorKind::Unsupported, "modules are loaded only on the phone"))
}

pub fn insmod(path: impl AsRef<Path>, params: &str) -> Result<()> {
    let path = path.as_ref();
    let f = fs::File::open(path).with_context(|| format!("open {}", path.display()))?;
    match finit_module(&f, params) {
        Ok(()) => Ok(()),
        // Already loaded is success for our purposes.
        Err(e) if e.raw_os_error() == Some(libc::EEXIST) => Ok(()),
        Err(e) => Err(e).with_context(|| format!("finit_module {}", path.display())),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn orders_dependencies_first() {
        let mut deps = BTreeMap::new();
        deps.insert("a.ko".to_string(), vec!["b.ko".to_string()]);
        deps.insert("b.ko".to_string(), vec!["c.ko".to_string()]);
        deps.insert("c.ko".to_string(), vec![]);
        let g = ModuleGraph { deps, ..Default::default() };
        let order = g.load_order(&["a.ko".to_string()]);
        assert_eq!(order, vec!["c.ko", "b.ko", "a.ko"]);
    }

    #[test]
    fn versioned_system_modules_take_precedence_over_the_flat_layout() {
        let dir = tempfile::tempdir().unwrap();
        let base = dir.path().join("lib/modules");
        let flat = dir.path().join("flatten/lib/modules");
        let versioned = base.join("6.1.157-android14");
        fs::create_dir_all(&versioned).unwrap();
        fs::create_dir_all(&flat).unwrap();

        assert_eq!(system_modules(&base, &flat, "6.1.157-android14"), flat);
        fs::write(versioned.join("modules.dep"), "").unwrap();
        assert_eq!(system_modules(&base, &flat, "6.1.157-android14"), versioned);
        assert_eq!(system_modules(&base, &flat, ""), flat);
        assert_eq!(system_modules(&base, &dir.path().join("missing"), "another-release"), base);
    }

    #[test]
    fn follows_the_index_across_sources_and_prefers_the_indexed_file() {
        let dir = tempfile::tempdir().unwrap();
        let vendor = dir.path().join("vendor");
        let system = dir.path().join("system");
        let rfkill = system.join("kernel/net/rfkill/rfkill.ko");
        fs::create_dir_all(rfkill.parent().unwrap()).unwrap();
        fs::create_dir_all(&vendor).unwrap();
        fs::write(&rfkill, []).unwrap();
        fs::write(system.join("rfkill.ko"), []).unwrap();
        fs::write(vendor.join("wlan.ko"), []).unwrap();
        fs::write(system.join("modules.dep"), "kernel/net/rfkill/rfkill.ko:\n").unwrap();
        fs::write(vendor.join("modules.dep"), "wlan.ko: rfkill.ko\n").unwrap();

        let dirs = [vendor.clone(), system];
        assert_eq!(load_paths(&dirs, &["rfkill".into()]).unwrap(), std::slice::from_ref(&rfkill));
        assert_eq!(load_paths(&dirs, &["wlan".into()]).unwrap(), [rfkill, vendor.join("wlan.ko")]);
    }

    #[test]
    fn strips_paths_to_basenames() {
        assert_eq!(basename("kernel/drivers/foo/bar.ko"), "bar.ko");
    }
}
