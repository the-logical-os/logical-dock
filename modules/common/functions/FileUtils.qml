pragma Singleton
import Quickshell

Singleton {
    id: root

    function trimFileProtocol(str) {
        if (str === undefined || str === null) return "";
        let s = str;
        if (typeof s !== "string") s = str.toString();
        return s.startsWith("file://") ? s.slice(7) : s;
    }

    function folderNameForPath(str) {
        if (typeof str !== "string") return "";
        const trimmed = trimFileProtocol(str);
        const noTrailing = trimmed.endsWith("/") ? trimmed.slice(0, -1) : trimmed;
        if (!noTrailing) return "";
        return noTrailing.split(/[\\/]/).pop();
    }

    function parentDirectory(str) {
        if (typeof str !== "string") return "";
        const trimmed = trimFileProtocol(str);
        const parts = trimmed.split(/[\\/]/);
        if (parts.length <= 1) return "";
        parts.pop();
        return parts.join("/");
    }
}
