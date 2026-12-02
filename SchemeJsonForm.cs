using System.Text.Json;
using System.Text.Json.Nodes;

namespace BrawlStacksEditor;

internal sealed class SchemeJsonForm : Form
{
    private readonly TextBox _jsonEditor = new();
    private readonly TextBox _searchBox = new();

    internal JsonObject? EditedScheme { get; private set; }

    internal SchemeJsonForm(JsonObject scheme)
    {
        Text = $"Edit Scheme JSON — {scheme["Name"]?.GetValue<string>() ?? "Unnamed scheme"}";
        StartPosition = FormStartPosition.CenterParent;
        MinimumSize = new Size(520, 360);
        ClientSize = new Size(860, 640);
        ShowInTaskbar = false;

        TableLayoutPanel layout = new()
        {
            Dock = DockStyle.Fill,
            Padding = new Padding(12),
            ColumnCount = 1,
            RowCount = 3,
        };
        layout.RowStyles.Add(new RowStyle(SizeType.AutoSize));
        layout.RowStyles.Add(new RowStyle(SizeType.Percent, 100));
        layout.RowStyles.Add(new RowStyle(SizeType.AutoSize));
        Controls.Add(layout);

        FlowLayoutPanel searchBar = new() { AutoSize = true, Dock = DockStyle.Fill, WrapContents = false };
        _searchBox.PlaceholderText = "Find in scheme JSON";
        _searchBox.Width = 225;
        _searchBox.KeyDown += (_, e) =>
        {
            if (e.KeyCode == Keys.Enter)
            {
                e.SuppressKeyPress = true;
                FindNext();
            }
        };
        Button findNext = new() { Text = "Find Next", AutoSize = true };
        findNext.Click += (_, _) => FindNext();
        searchBar.Controls.Add(_searchBox);
        searchBar.Controls.Add(findNext);
        layout.Controls.Add(searchBar, 0, 0);

        _jsonEditor.Dock = DockStyle.Fill;
        _jsonEditor.Multiline = true;
        _jsonEditor.AcceptsReturn = true;
        _jsonEditor.AcceptsTab = true;
        _jsonEditor.ScrollBars = ScrollBars.Both;
        _jsonEditor.WordWrap = false;
        _jsonEditor.MaxLength = int.MaxValue;
        _jsonEditor.Font = new Font(FontFamily.GenericMonospace, 10);
        _jsonEditor.Text = ConfigDefinitions.SerializeNode(scheme).ReplaceLineEndings("\r\n");
        layout.Controls.Add(_jsonEditor, 0, 1);

        FlowLayoutPanel buttons = new()
        {
            AutoSize = true,
            Dock = DockStyle.Fill,
            FlowDirection = FlowDirection.RightToLeft,
            WrapContents = false,
        };
        Button cancel = new() { Text = "Cancel", AutoSize = true, DialogResult = DialogResult.Cancel };
        Button apply = new() { Text = "Apply", AutoSize = true };
        apply.Click += (_, _) => Apply();
        buttons.Controls.Add(cancel);
        buttons.Controls.Add(apply);
        layout.Controls.Add(buttons, 0, 2);
        CancelButton = cancel;
        ActiveControl = _jsonEditor;
    }

    protected override bool ProcessCmdKey(ref Message message, Keys keyData)
    {
        if (keyData == (Keys.Control | Keys.F))
        {
            _searchBox.Focus();
            _searchBox.SelectAll();
            return true;
        }
        return base.ProcessCmdKey(ref message, keyData);
    }

    private void FindNext()
    {
        string query = _searchBox.Text;
        if (query.Length == 0)
        {
            return;
        }

        string text = _jsonEditor.Text;
        int start = _jsonEditor.SelectionStart + _jsonEditor.SelectionLength;
        int match = text.IndexOf(query, start, StringComparison.OrdinalIgnoreCase);
        if (match < 0 && start > 0)
        {
            match = text.IndexOf(query, StringComparison.OrdinalIgnoreCase);
        }
        if (match < 0)
        {
            MessageBox.Show(this, "No matching text found.", "Find in Scheme JSON");
            return;
        }

        _jsonEditor.Focus();
        _jsonEditor.Select(match, query.Length);
        _jsonEditor.ScrollToCaret();
    }

    private void Apply()
    {
        try
        {
            if (JsonNode.Parse(_jsonEditor.Text) is not JsonObject scheme)
            {
                throw new InvalidDataException("The scheme must be a JSON object.");
            }

            if ((scheme["Name"] is JsonNode name && name.GetValueKind() != JsonValueKind.String) ||
                (scheme["Selected"] is JsonNode selected && selected.GetValueKind() is not
                    (JsonValueKind.True or JsonValueKind.False)))
            {
                throw new InvalidDataException("Name must be a string and Selected must be true or false.");
            }

            if (scheme["GameControls"] is JsonNode controls &&
                (controls is not JsonArray controlArray || controlArray.Any(control => control is not JsonObject)))
            {
                throw new InvalidDataException("GameControls must be an array of JSON objects.");
            }

            EditedScheme = scheme;
            DialogResult = DialogResult.OK;
        }
        catch (Exception ex) when (ex is JsonException or InvalidDataException or ArgumentException)
        {
            MessageBox.Show(this, ex.Message, "Invalid Scheme JSON", MessageBoxButtons.OK, MessageBoxIcon.Error);
            _jsonEditor.Focus();
        }
    }
}
