import React from "react";

interface MarkdownViewProps {
  text: string;
  onOpenUrl?: (url: string) => void;
  onImageClick?: (title: string, url: string) => void;
}

interface ParsedImg {
  src: string;
  alt: string;
  width?: string;
}

function parseImgTokens(line: string): ParsedImg[] {
  const imgs: ParsedImg[] = [];
  // HTML <img ...>
  const htmlRe = /<img\b[^>]*>/gi;
  let m: RegExpExecArray | null;
  while ((m = htmlRe.exec(line)) !== null) {
    const tag = m[0];
    const srcM = /\bsrc=["'](https?:\/\/[^"']+)["']/i.exec(tag);
    if (!srcM) continue;
    const altM = /\balt=["']([^"']*)["']/i.exec(tag);
    const widthM = /\bwidth=["']([^"']+)["']/i.exec(tag);
    imgs.push({
      src: srcM[1],
      alt: altM ? altM[1] : "",
      width: widthM ? widthM[1] : undefined,
    });
  }
  // Markdown ![alt](https://...)
  const mdRe = /!\[([^\]]*)\]\((https?:\/\/[^)\s]+)\)/g;
  while ((m = mdRe.exec(line)) !== null) {
    imgs.push({ src: m[2], alt: m[1] || "" });
  }
  return imgs;
}

function isPureImageOrWrapperLine(line: string): boolean {
  const stripped = line
    .replace(/<\/?p\b[^>]*>/gi, "")
    .replace(/<br\s*\/?>/gi, "")
    .replace(/<img\b[^>]*>/gi, "")
    .replace(/!\[[^\]]*\]\(https?:\/\/[^)\s]+\)/g, "")
    .trim();
  return stripped.length === 0;
}

function renderInline(
  line: string,
  onOpenUrl?: (url: string) => void,
  onImageClick?: (title: string, url: string) => void
): React.ReactNode[] {
  const nodes: React.ReactNode[] = [];
  // Matches: `code`, **bold**, ~~strike~~, *italic*, ![alt](url), [label](url), bare https://...
  const re =
    /(`[^`]+`|\*\*[^*]+\*\*|~~[^~]+~~|\*[^*\s][^*]*\*|!\[[^\]]*\]\(https?:\/\/[^)\s]+\)|\[[^\]]+\]\(https?:\/\/[^)\s]+\)|https?:\/\/[^\s<)"]+)/g;
  let last = 0;
  let key = 0;
  let m: RegExpExecArray | null;
  while ((m = re.exec(line)) !== null) {
    if (m.index > last) {
      nodes.push(line.slice(last, m.index));
    }
    const tok = m[0];
    if (tok.startsWith("`") && tok.endsWith("`")) {
      nodes.push(
        <code
          key={key++}
          style={{
            fontFamily: "var(--mono)",
            fontSize: "0.9em",
            background: "rgba(255,255,255,0.08)",
            border: "1px solid rgba(255,255,255,0.08)",
            borderRadius: 4,
            padding: "1px 5px",
          }}
        >
          {tok.slice(1, -1)}
        </code>
      );
    } else if (tok.startsWith("**") && tok.endsWith("**")) {
      nodes.push(
        <strong key={key++} style={{ color: "#f3f4f6" }}>
          {renderInline(tok.slice(2, -2), onOpenUrl, onImageClick)}
        </strong>
      );
    } else if (tok.startsWith("~~") && tok.endsWith("~~")) {
      nodes.push(
        <del key={key++} style={{ opacity: 0.7 }}>
          {tok.slice(2, -2)}
        </del>
      );
    } else if (tok.startsWith("*") && tok.endsWith("*")) {
      nodes.push(<em key={key++}>{tok.slice(1, -1)}</em>);
    } else if (tok.startsWith("![")) {
      const splitIdx = tok.indexOf("](");
      const alt = tok.slice(2, splitIdx);
      const url = tok.slice(splitIdx + 2, -1);
      nodes.push(
        <img
          key={key++}
          src={url}
          alt={alt}
          onClick={() => onImageClick?.(alt || "Image", url)}
          style={{
            maxWidth: "100%",
            maxHeight: 240,
            borderRadius: 6,
            border: "1px solid var(--border)",
            cursor: onImageClick ? "zoom-in" : "default",
            verticalAlign: "middle",
            margin: "4px 4px 4px 0",
          }}
        />
      );
    } else if (tok.startsWith("[")) {
      const splitIdx = tok.indexOf("](");
      const label = tok.slice(1, splitIdx);
      const url = tok.slice(splitIdx + 2, -1);
      nodes.push(
        <a
          key={key++}
          href={url}
          onClick={(e) => {
            e.preventDefault();
            onOpenUrl?.(url);
          }}
          style={{ color: "#60a5fa", textDecoration: "underline", cursor: "pointer" }}
        >
          {label}
        </a>
      );
    } else if (tok.startsWith("http://") || tok.startsWith("https://")) {
      nodes.push(
        <a
          key={key++}
          href={tok}
          onClick={(e) => {
            e.preventDefault();
            onOpenUrl?.(tok);
          }}
          style={{
            color: "#60a5fa",
            textDecoration: "underline",
            wordBreak: "break-all",
            cursor: "pointer",
          }}
        >
          {tok}
        </a>
      );
    } else {
      nodes.push(tok);
    }
    last = m.index + tok.length;
  }
  if (last < line.length) {
    nodes.push(line.slice(last));
  }
  return nodes;
}

export const MarkdownView: React.FC<MarkdownViewProps> = ({
  text,
  onOpenUrl,
  onImageClick,
}) => {
  const lines = text.replace(/\r\n/g, "\n").split("\n");
  const blocks: React.ReactNode[] = [];
  let i = 0;
  let key = 0;

  while (i < lines.length) {
    const raw = lines[i];
    const trimmed = raw.trim();

    if (!trimmed) {
      i++;
      continue;
    }

    // HTML / Markdown image gallery block (e.g. <p><img ... /><img ... /></p> or ![...](...))
    if (isPureImageOrWrapperLine(trimmed)) {
      const gallery: ParsedImg[] = [];
      let j = i;
      while (j < lines.length) {
        const t = lines[j].trim();
        if (!t) {
          j++;
          continue;
        }
        if (isPureImageOrWrapperLine(t)) {
          gallery.push(...parseImgTokens(t));
          j++;
        } else {
          break;
        }
      }
      if (gallery.length > 0) {
        blocks.push(
          <div
            key={key++}
            style={{
              display: "flex",
              flexWrap: "wrap",
              gap: 8,
              margin: "6px 0 12px",
              alignItems: "flex-start",
            }}
          >
            {gallery.map((img, idx) => (
              <img
                key={idx}
                src={img.src}
                alt={img.alt}
                title={img.alt || undefined}
                onClick={() => onImageClick?.(img.alt || "Preview", img.src)}
                style={{
                  width:
                    gallery.length >= 2
                      ? `calc(${Math.floor(100 / Math.min(gallery.length, 3))}% - 6px)`
                      : img.width || "auto",
                  maxWidth: "100%",
                  maxHeight: gallery.length >= 2 ? 150 : 240,
                  objectFit: "cover",
                  borderRadius: 6,
                  border: "1px solid var(--border)",
                  background: "#141518",
                  cursor: onImageClick ? "zoom-in" : "default",
                }}
              />
            ))}
          </div>
        );
        i = j;
        continue;
      }
      // Bare <p> or </p> with no images
      i++;
      continue;
    }

    // Fenced code block
    if (trimmed.startsWith("```")) {
      const codeLines: string[] = [];
      i++;
      while (i < lines.length && !lines[i].trim().startsWith("```")) {
        codeLines.push(lines[i]);
        i++;
      }
      if (i < lines.length) i++;
      blocks.push(
        <pre
          key={key++}
          style={{
            fontFamily: "var(--mono)",
            fontSize: 12,
            lineHeight: 1.5,
            background: "#14161b",
            border: "1px solid var(--border)",
            borderRadius: 6,
            padding: "8px 10px",
            overflowX: "auto",
            margin: "6px 0 10px",
            color: "#dbeafe",
          }}
        >
          <code>{codeLines.join("\n")}</code>
        </pre>
      );
      continue;
    }

    // Horizontal rule
    if (/^(-{3,}|\*{3,}|_{3,})$/.test(trimmed)) {
      blocks.push(
        <hr
          key={key++}
          style={{ border: 0, borderTop: "1px solid var(--border)", margin: "10px 0" }}
        />
      );
      i++;
      continue;
    }

    // Headings
    const headingMatch = /^(#{1,6})\s+(.+)$/.exec(trimmed);
    if (headingMatch) {
      const level = headingMatch[1].length;
      const sizes = [17, 15.5, 14.5, 13.5, 13, 12.5];
      blocks.push(
        <div
          key={key++}
          style={{
            fontSize: sizes[level - 1] || 13,
            fontWeight: 700,
            color: "#f3f4f6",
            margin: level <= 2 ? "12px 0 6px" : "9px 0 4px",
            paddingBottom: level <= 2 ? 4 : 0,
            borderBottom: level <= 2 ? "1px solid rgba(255,255,255,0.08)" : "none",
          }}
        >
          {renderInline(headingMatch[2], onOpenUrl)}
        </div>
      );
      i++;
      continue;
    }

    // Markdown table
    if (
      trimmed.includes("|") &&
      i + 1 < lines.length &&
      /^\s*\|?[\s:-]+\|[\s|:-]*$/.test(lines[i + 1].trim())
    ) {
      const splitRow = (r: string) =>
        r
          .trim()
          .replace(/^\|/, "")
          .replace(/\|$/, "")
          .split("|")
          .map((c) => c.trim());
      const headers = splitRow(raw);
      i += 2;
      const rows: string[][] = [];
      while (i < lines.length && lines[i].trim().includes("|") && lines[i].trim()) {
        rows.push(splitRow(lines[i]));
        i++;
      }
      blocks.push(
        <div key={key++} style={{ overflowX: "auto", margin: "8px 0 10px" }}>
          <table
            style={{
              width: "100%",
              borderCollapse: "collapse",
              fontSize: 12.5,
            }}
          >
            <thead>
              <tr>
                {headers.map((h, ci) => (
                  <th
                    key={ci}
                    style={{
                      textAlign: "left",
                      padding: "6px 8px",
                      borderBottom: "1px solid var(--border)",
                      background: "rgba(255,255,255,0.04)",
                      color: "#f3f4f6",
                    }}
                  >
                    {renderInline(h, onOpenUrl)}
                  </th>
                ))}
              </tr>
            </thead>
            <tbody>
              {rows.map((r, ri) => (
                <tr key={ri}>
                  {headers.map((_, ci) => (
                    <td
                      key={ci}
                      style={{
                        padding: "5px 8px",
                        borderBottom: "1px solid rgba(255,255,255,0.06)",
                      }}
                    >
                      {renderInline(r[ci] || "", onOpenUrl)}
                    </td>
                  ))}
                </tr>
              ))}
            </tbody>
          </table>
        </div>
      );
      continue;
    }

    // Blockquote
    if (trimmed.startsWith(">")) {
      const quoteLines: string[] = [];
      while (i < lines.length && lines[i].trim().startsWith(">")) {
        quoteLines.push(lines[i].trim().replace(/^>\s?/, ""));
        i++;
      }
      blocks.push(
        <blockquote
          key={key++}
          style={{
            margin: "6px 0 10px",
            padding: "4px 10px",
            borderLeft: "3px solid var(--accent)",
            background: "rgba(255,255,255,0.03)",
            color: "#cbd5e1",
          }}
        >
          {quoteLines.map((ql, qi) => (
            <div key={qi}>{renderInline(ql, onOpenUrl)}</div>
          ))}
        </blockquote>
      );
      continue;
    }

    // Unordered list
    if (/^([-*•])\s+/.test(trimmed)) {
      const items: string[] = [];
      while (i < lines.length && /^([-*•])\s+/.test(lines[i].trim())) {
        items.push(lines[i].trim().replace(/^([-*•])\s+/, ""));
        i++;
      }
      blocks.push(
        <ul
          key={key++}
          style={{ margin: "4px 0 10px", paddingLeft: 20, lineHeight: 1.65 }}
        >
          {items.map((it, ii) => (
            <li key={ii} style={{ marginBottom: 3 }}>
              {renderInline(it, onOpenUrl)}
            </li>
          ))}
        </ul>
      );
      continue;
    }

    // Ordered list
    if (/^\d+\.\s+/.test(trimmed)) {
      const items: string[] = [];
      while (i < lines.length && /^\d+\.\s+/.test(lines[i].trim())) {
        items.push(lines[i].trim().replace(/^\d+\.\s+/, ""));
        i++;
      }
      blocks.push(
        <ol
          key={key++}
          style={{ margin: "4px 0 10px", paddingLeft: 22, lineHeight: 1.65 }}
        >
          {items.map((it, ii) => (
            <li key={ii} style={{ marginBottom: 3 }}>
              {renderInline(it, onOpenUrl)}
            </li>
          ))}
        </ol>
      );
      continue;
    }

    // Paragraph (collect consecutive plain lines)
    const paraLines: string[] = [];
    while (
      i < lines.length &&
      lines[i].trim() &&
      !isPureImageOrWrapperLine(lines[i].trim()) &&
      !lines[i].trim().startsWith("```") &&
      !/^#{1,6}\s+/.test(lines[i].trim()) &&
      !/^([-*•])\s+/.test(lines[i].trim()) &&
      !/^\d+\.\s+/.test(lines[i].trim()) &&
      !lines[i].trim().startsWith(">") &&
      !/^(-{3,}|\*{3,}|_{3,})$/.test(lines[i].trim())
    ) {
      paraLines.push(lines[i].trim());
      i++;
    }
    blocks.push(
      <p key={key++} style={{ margin: "0 0 8px", lineHeight: 1.65 }}>
        {paraLines.map((pl, pi) => (
          <React.Fragment key={pi}>
            {pi > 0 && <br />}
            {renderInline(pl, onOpenUrl, onImageClick)}
          </React.Fragment>
        ))}
      </p>
    );
  }

  return <div style={{ fontSize: 13, color: "#dce1eb" }}>{blocks}</div>;
};
