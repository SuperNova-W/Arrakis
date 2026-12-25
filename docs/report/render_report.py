#!/usr/bin/env python3
"""Render the adjacent Markdown engineering report to a paginated PDF.

This is report artifact tooling only. It is not part of Arrakis ingestion, research, or service code.
Requires `reportlab` from the environment used to render the artifact.
"""

from __future__ import annotations

import html
import re
import sys
from pathlib import Path
from xml.sax.saxutils import quoteattr

from reportlab.lib import colors
from reportlab.lib.enums import TA_CENTER, TA_JUSTIFY, TA_LEFT
from reportlab.lib.pagesizes import letter
from reportlab.lib.styles import ParagraphStyle, getSampleStyleSheet
from reportlab.lib.units import inch
from reportlab.platypus import (
    HRFlowable,
    KeepTogether,
    LongTable,
    PageBreak,
    Paragraph,
    Preformatted,
    SimpleDocTemplate,
    Spacer,
    TableStyle,
)


ROOT = Path(__file__).resolve().parent
SOURCE = ROOT / "arrakis-streaming-technical-report.md"
OUTPUT = ROOT / "arrakis-streaming-technical-report.pdf"


def inline(text: str) -> str:
    value = html.escape(text, quote=False)
    value = re.sub(r"`([^`]+)`", r'<font name="Courier">\1</font>', value)
    value = re.sub(r"\*\*([^*]+)\*\*", r"<b>\1</b>", value)
    value = re.sub(r"(?<!\*)\*([^*]+)\*(?!\*)", r"<i>\1</i>", value)

    def link(match: re.Match[str]) -> str:
        label = match.group(1)
        href = html.escape(match.group(2), quote=True)
        return f'<link href={quoteattr(href)} color="#1464a5"><u>{label}</u></link>'

    return re.sub(r"\[([^\]]+)\]\(([^)]+)\)", link, value)


def split_table_row(line: str) -> list[str]:
    return [cell.strip() for cell in line.strip().strip("|").split("|")]


def main() -> None:
    markdown = SOURCE.read_text(encoding="utf-8").replace("\u2013", "-").replace("\u2014", "-").replace("\u2011", "-")
    lines = markdown.splitlines()
    styles = getSampleStyleSheet()
    styles.add(ParagraphStyle(
        name="ReportTitle", parent=styles["Title"], fontName="Helvetica-Bold", fontSize=22,
        leading=27, textColor=colors.HexColor("#17324d"), alignment=TA_LEFT, spaceAfter=12,
    ))
    styles.add(ParagraphStyle(
        name="ReportSubtitle", parent=styles["Normal"], fontName="Helvetica", fontSize=9.4,
        leading=13, textColor=colors.HexColor("#475569"), spaceAfter=16,
    ))
    styles.add(ParagraphStyle(
        name="ReportH1", parent=styles["Heading1"], fontName="Helvetica-Bold", fontSize=14.2,
        leading=17, textColor=colors.HexColor("#17324d"), spaceBefore=13, spaceAfter=6,
        keepWithNext=True,
    ))
    styles.add(ParagraphStyle(
        name="ReportH2", parent=styles["Heading2"], fontName="Helvetica-Bold", fontSize=11.5,
        leading=14, textColor=colors.HexColor("#245b7a"), spaceBefore=10, spaceAfter=4,
        keepWithNext=True,
    ))
    styles.add(ParagraphStyle(
        name="ReportBody", parent=styles["BodyText"], fontName="Helvetica", fontSize=9.5,
        leading=13.4, alignment=TA_JUSTIFY, spaceAfter=6, textColor=colors.HexColor("#1f2937"),
    ))
    styles.add(ParagraphStyle(
        name="ReportBullet", parent=styles["BodyText"], fontName="Helvetica", fontSize=9.25,
        leading=12.5, leftIndent=16, firstLineIndent=-9, spaceAfter=3,
    ))
    styles.add(ParagraphStyle(
        name="ReportTable", parent=styles["BodyText"], fontName="Helvetica", fontSize=7.3,
        leading=9, spaceAfter=0,
    ))
    styles.add(ParagraphStyle(
        name="ReportTableHead", parent=styles["BodyText"], fontName="Helvetica-Bold", fontSize=7.4,
        leading=9.2, textColor=colors.white,
    ))
    styles.add(ParagraphStyle(
        name="ReportCode", parent=styles["Code"], fontName="Courier", fontSize=7.2,
        leading=9.2, leftIndent=5, rightIndent=5, textColor=colors.HexColor("#17324d"),
    ))

    story = []
    index = 0
    first_h1_seen = False
    while index < len(lines):
        current = lines[index]
        if not current.strip():
            index += 1
            continue
        if current.startswith("```"):
            index += 1
            code = []
            while index < len(lines) and not lines[index].startswith("```"):
                code.append(lines[index])
                index += 1
            index += 1
            story.append(Preformatted("\n".join(code), styles["ReportCode"], maxLineLength=105))
            story.append(Spacer(1, 4))
            continue
        if current.startswith("# "):
            text = current[2:].strip()
            if not first_h1_seen:
                story.append(Paragraph(inline(text), styles["ReportTitle"]))
                first_h1_seen = True
            else:
                story.append(Paragraph(inline(text), styles["ReportH1"]))
            index += 1
            continue
        if current.startswith("## "):
            if current[3:].strip() == "References":
                story.append(PageBreak())
            story.append(Paragraph(inline(current[3:].strip()), styles["ReportH1"]))
            index += 1
            continue
        if current.startswith("### "):
            story.append(Paragraph(inline(current[4:].strip()), styles["ReportH2"]))
            index += 1
            continue
        if current.startswith("---"):
            story.append(HRFlowable(width="100%", thickness=0.5, color=colors.HexColor("#cbd5e1"), spaceBefore=3, spaceAfter=7))
            index += 1
            continue
        if current.startswith("|") and index + 1 < len(lines) and re.match(r"^\|?\s*:?-{3,}", lines[index + 1]):
            table_lines = [current]
            index += 2
            while index < len(lines) and lines[index].startswith("|"):
                table_lines.append(lines[index])
                index += 1
            parsed = [split_table_row(line) for line in table_lines]
            column_count = max(len(row) for row in parsed)
            width = 7.05 * inch / column_count
            data = []
            for row_number, row in enumerate(parsed):
                row = row + [""] * (column_count - len(row))
                style = "ReportTableHead" if row_number == 0 else "ReportTable"
                data.append([Paragraph(inline(cell), styles[style]) for cell in row])
            table = LongTable(data, colWidths=[width] * column_count, repeatRows=1, hAlign="LEFT")
            table.setStyle(TableStyle([
                ("BACKGROUND", (0, 0), (-1, 0), colors.HexColor("#245b7a")),
                ("TEXTCOLOR", (0, 0), (-1, 0), colors.white),
                ("ROWBACKGROUNDS", (0, 1), (-1, -1), [colors.white, colors.HexColor("#f1f5f9")]),
                ("GRID", (0, 0), (-1, -1), 0.35, colors.HexColor("#cbd5e1")),
                ("VALIGN", (0, 0), (-1, -1), "TOP"),
                ("LEFTPADDING", (0, 0), (-1, -1), 5),
                ("RIGHTPADDING", (0, 0), (-1, -1), 5),
                ("TOPPADDING", (0, 0), (-1, -1), 4),
                ("BOTTOMPADDING", (0, 0), (-1, -1), 4),
            ]))
            story.extend([table, Spacer(1, 7)])
            continue
        if re.match(r"^\s*[-*]\s+", current):
            while index < len(lines) and re.match(r"^\s*[-*]\s+", lines[index]):
                item = re.sub(r"^\s*[-*]\s+", "", lines[index]).strip()
                story.append(Paragraph("&#8226; " + inline(item), styles["ReportBullet"]))
                index += 1
            story.append(Spacer(1, 3))
            continue
        if re.match(r"^\s*\d+\.\s+", current):
            number = None
            while index < len(lines) and re.match(r"^\s*\d+\.\s+", lines[index]):
                match = re.match(r"^\s*(\d+)\.\s+(.*)$", lines[index])
                number, item = match.group(1), match.group(2).strip()
                story.append(Paragraph(f"{number}. &nbsp;{inline(item)}", styles["ReportBullet"]))
                index += 1
            story.append(Spacer(1, 3))
            continue

        paragraph = [current.strip()]
        index += 1
        while index < len(lines) and lines[index].strip() and not lines[index].startswith(("#", "```", "|", "---")) and not re.match(r"^\s*(?:[-*]\s+|\d+\.\s+)", lines[index]):
            paragraph.append(lines[index].strip())
            index += 1
        text = " ".join(paragraph)
        if text.startswith("**Status:**"):
            story.append(Paragraph(inline(text), styles["ReportSubtitle"]))
        else:
            story.append(Paragraph(inline(text), styles["ReportBody"]))

    doc = SimpleDocTemplate(
        str(OUTPUT), pagesize=letter, rightMargin=0.72 * inch, leftMargin=0.72 * inch,
        topMargin=0.72 * inch, bottomMargin=0.66 * inch, title="Arrakis Streaming Technical Report",
        author="Arrakis project", subject="Evidence-backed streaming systems report",
    )

    def page(canvas, document):
        canvas.saveState()
        page_width, page_height = letter
        canvas.setFont("Helvetica", 7.5)
        canvas.setFillColor(colors.HexColor("#64748b"))
        canvas.drawString(0.72 * inch, page_height - 0.42 * inch, "ARRAKIS  |  ENGINEERING REPORT  |  2026-12-04")
        canvas.drawRightString(page_width - 0.72 * inch, 0.42 * inch, f"Page {document.page}")
        canvas.setStrokeColor(colors.HexColor("#cbd5e1"))
        canvas.setLineWidth(0.4)
        canvas.line(0.72 * inch, page_height - 0.48 * inch, page_width - 0.72 * inch, page_height - 0.48 * inch)
        canvas.restoreState()

    doc.build(story, onFirstPage=page, onLaterPages=page)
    print(OUTPUT)


if __name__ == "__main__":
    main()
