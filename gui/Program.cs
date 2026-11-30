using System.Diagnostics;
using System.Globalization;
using System.Text;
using System.Text.RegularExpressions;
using System.Runtime.InteropServices;
using System.Windows.Forms;

namespace R125SeedFinder.Gui;

internal static class Program
{
    [STAThread]
    private static void Main()
    {
        ApplicationConfiguration.Initialize();
        Application.Run(new Dashboard());
    }
}

internal sealed class Dashboard : Form
{
    readonly Color bg = Color.FromArgb(14, 18, 24), panel = Color.FromArgb(23, 29, 38), line = Color.FromArgb(43, 52, 64), orange = Color.FromArgb(244, 139, 54), text = Color.FromArgb(226, 232, 239), muted = Color.FromArgb(139, 151, 166);
    readonly TextBox exe = new() { Text = @"Backends\CPU\r125_island_finder.exe", Width = 250 };
    readonly ComboBox backend = Choice("CPU", "AMD HIP");
    readonly ComboBox mode = Choice("Exhaustive", "Record hunt (empirical)");
    readonly TextBox first = new() { Text = "0", Width = 140 }, count = new() { Text = "100000", Width = 100 }, radius = new() { Text = "8", Width = 70 }, minBlocks = new() { Text = "5000", Width = 90 }, threads = new() { Text = Environment.ProcessorCount.ToString(), Width = 70 };
    readonly CheckBox coarseTopology = new() { Text = "Coarse topology filter (empirical)", ForeColor = Color.White, AutoSize = true };
    readonly TextBox topologyMinimum = new() { Text = "5", Width = 60 }, topologyRescue = new() { Text = "64", Width = 60 }, scoutMinimum = new() { Text = "16", Width = 60 }, scoutBatch = new() { Text = "2048", Width = 70 };
    readonly CheckBox unlimited = new() { Text = "Continue in batches until stopped", ForeColor = Color.White, AutoSize = true };
    readonly Button start = new() { Text = "START SEARCH", Width = 150, Height = 38 }, stop = new() { Text = "STOP", Width = 90, Height = 38, Enabled = false };
    readonly Label bestValue = Metric("—"), screenedValue = Metric("0"), rateValue = Metric("0 /s"), verifiedValue = Metric("0"), elapsedValue = Metric("00:00:00");
    readonly Label status = new() { Text = "STOPPED", ForeColor = Color.FromArgb(153, 165, 179), AutoSize = true };
    readonly DataGridView grid = new() { Dock = DockStyle.Fill, ReadOnly = true, AllowUserToAddRows = false, AutoSizeColumnsMode = DataGridViewAutoSizeColumnsMode.Fill, SelectionMode = DataGridViewSelectionMode.FullRowSelect, MultiSelect = false, BackgroundColor = Color.FromArgb(19, 24, 32), BorderStyle = BorderStyle.None, RowHeadersVisible = false };
    readonly RichTextBox log = new() { Dock = DockStyle.Fill, ReadOnly = true, BackColor = Color.FromArgb(13, 17, 23), ForeColor = Color.FromArgb(180, 195, 210), BorderStyle = BorderStyle.None, Font = new Font("Consolas", 9) };
    readonly HeightPreview preview = new() { Dock = DockStyle.Fill, Message = "No verified island height map selected." };
    readonly System.Windows.Forms.Timer clock = new() { Interval = 250 };
    CancellationTokenSource? cancellation; readonly List<string[]> results=new(); long screened, exact, startSeed; readonly Stopwatch elapsed = new(); string outputDir = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "R125ExtremeHillsSeedFinder", "results");

    public Dashboard()
    {
        Text = "Extreme Hills | Seed Finder"; AutoScaleMode = AutoScaleMode.Dpi; MinimumSize = new Size(1180, 760); Size = new Size(1460, 920); BackColor = bg; ForeColor = text; Font = new Font("Segoe UI", 9); StartPosition = FormStartPosition.CenterScreen;
        var root = new TableLayoutPanel { Dock = DockStyle.Fill, ColumnCount = 1, RowCount = 4, Padding = new Padding(16), BackColor = bg };
        root.RowStyles.Add(new RowStyle(SizeType.Absolute, 64)); root.RowStyles.Add(new RowStyle(SizeType.Absolute, 94)); root.RowStyles.Add(new RowStyle(SizeType.Percent, 100)); root.RowStyles.Add(new RowStyle(SizeType.Absolute, 190)); Controls.Add(root);
        root.Controls.Add(Header(), 0, 0); root.Controls.Add(Stats(), 0, 1); root.Controls.Add(MainPanels(), 0, 2); root.Controls.Add(LogPanel(), 0, 3);
        SetupGrid(); start.BackColor = orange; start.ForeColor = Color.FromArgb(20, 21, 24); start.FlatStyle = FlatStyle.Flat; start.Font = new Font("Segoe UI Semibold", 9); stop.FlatStyle = FlatStyle.Flat; stop.BackColor = Color.FromArgb(50, 58, 69); stop.ForeColor = text;
        start.Click += async (_, _) => await RunSearch(); stop.Click += (_, _) => cancellation?.Cancel(); backend.SelectedIndexChanged += (_, _) => SelectBundledEngine(); backend.SelectionChangeCommitted += (_, _) => SelectBundledEngine(); clock.Tick += (_, _) => elapsedValue.Text = elapsed.Elapsed.ToString(@"hh\:mm\:ss"); clock.Start(); LoadExistingResults(); SelectBundledEngine();
        FormClosing += (_, _) => cancellation?.Cancel();
        Shown += (_, _) => ConfigureMainSplitter();
        DpiChanged += (_, _) => BeginInvoke(ConfigureMainSplitter);
    }
    static ComboBox Choice(params string[] values) { var c = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList, Width = 155 }; c.Items.AddRange(values); c.SelectedIndex = 0; return c; }
    Label Title(string s) => new() { Text = s, ForeColor = muted, AutoSize = true, Font = new Font("Segoe UI", 8, FontStyle.Bold) };
    static Label Metric(string s) => new() { Text = s, AutoSize = true, ForeColor = Color.White, Font = new Font("Segoe UI Semibold", 20, FontStyle.Bold) };
    Panel Card(string name, Label value) { var p = Box(); p.Padding = new Padding(14, 10, 8, 8); var stack = new FlowLayoutPanel { Dock = DockStyle.Fill, FlowDirection = FlowDirection.TopDown, WrapContents = false }; stack.Controls.Add(Title(name)); stack.Controls.Add(value); p.Controls.Add(stack); return p; }
    Panel Box() => new() { BackColor = panel, Margin = new Padding(4), BorderStyle = BorderStyle.FixedSingle };
    Control Header() { var p = new Panel { Dock = DockStyle.Fill, BackColor = bg }; var name = new Label { Text = "EXTREME HILLS  /  SEED FINDER", Font = new Font("Segoe UI Semibold", 17, FontStyle.Bold), ForeColor = Color.White, AutoSize = true, Location = new Point(4, 10) }; var sub = new Label { Text = "MINECRAFT JAVA 1.2.5    —    GPU RECORD HUNT + EXACT VERIFICATION", ForeColor = muted, AutoSize = true, Location = new Point(6, 40), Font = new Font("Segoe UI", 8, FontStyle.Bold) }; status.Location = new Point(Width - 155, 20); p.Resize += (_, _) => status.Location = new Point(p.Width - 140, 23); p.Controls.Add(name); p.Controls.Add(sub); p.Controls.Add(status); return p; }
    Control Stats() { var p = new TableLayoutPanel { Dock = DockStyle.Fill, ColumnCount = 5, RowCount = 1, BackColor = bg }; for (int i=0;i<5;i++) p.ColumnStyles.Add(new ColumnStyle(SizeType.Percent,20)); p.Controls.Add(Card("BEST ISLAND", bestValue)); p.Controls.Add(Card("SEEDS SCREENED", screenedValue)); p.Controls.Add(Card("OVERALL RATE", rateValue)); p.Controls.Add(Card("EXACT VERIFIED", verifiedValue)); p.Controls.Add(Card("ELAPSED", elapsedValue)); return p; }
    SplitContainer? mainSplit;
    Control MainPanels() { var split = new SplitContainer { Dock = DockStyle.Fill, BackColor = bg, Panel1MinSize = 0, Panel2MinSize = 0 }; mainSplit=split; split.Panel1.Controls.Add(ControlsPanel()); split.Panel2.Controls.Add(ResultsPanel()); split.SizeChanged += (_, _) => ConfigureMainSplitter(); split.HandleCreated += (_, _) => ConfigureMainSplitter(); return split; }
    void ConfigureMainSplitter()
    {
        var split=mainSplit;if(split is null||split.IsDisposed||split.ClientSize.Width<=split.SplitterWidth+1)return;
        int usable=split.ClientSize.Width-split.SplitterWidth;double scale=DeviceDpi/96.0;
        int min1=(int)Math.Round(330*scale),min2=(int)Math.Round(570*scale);
        if(min1+min2>usable){min1=(int)Math.Round(usable*(330.0/900.0));min2=usable-min1;}
        int distance=Math.Clamp((int)Math.Round(350*scale),min1,Math.Max(min1,usable-min2));
        // Clear old constraints before applying new ones; otherwise resizing
        // across a DPI/width boundary can transiently violate WinForms limits.
        split.Panel1MinSize=0;split.Panel2MinSize=0;split.SplitterDistance=distance;
        split.Panel1MinSize=min1;split.Panel2MinSize=min2;
        split.SplitterDistance=Math.Clamp(distance,min1,Math.Max(min1,usable-min2));
    }
    Control ControlsPanel() { var box = Box(); box.Dock = DockStyle.Fill; var flow = new FlowLayoutPanel { Dock = DockStyle.Fill, AutoScroll = true, FlowDirection = FlowDirection.TopDown, WrapContents = false, Padding = new Padding(14), BackColor = panel }; box.Controls.Add(flow); flow.Controls.Add(Title("SEARCH CONFIGURATION")); AddRow(flow, "Engine executable", exe, 280); AddRow(flow, "Backend", backend); AddRow(flow, "Search mode", mode); AddRow(flow, "Starting seed", first); AddRow(flow, "Seeds per batch", count); AddRow(flow, "Chunk radius", radius); AddRow(flow, "Minimum blocks", minBlocks); AddRow(flow, "CPU threads", threads); flow.Controls.Add(coarseTopology); AddRow(flow, "Topology minimum cells", topologyMinimum); AddRow(flow, "Topology scout rescue", topologyRescue); AddRow(flow, "Scout minimum high", scoutMinimum); AddRow(flow, "GPU scout batch", scoutBatch); flow.Controls.Add(unlimited); var buttons = new FlowLayoutPanel { Width = 300, Height = 48, Margin = new Padding(0,10,0,0) }; buttons.Controls.Add(start); buttons.Controls.Add(stop); flow.Controls.Add(buttons); flow.Controls.Add(new Label { Text = "Record hunt is empirical and can miss islands. Every retained candidate is rechecked by the exact CPU verifier.", MaximumSize = new Size(292,0), ForeColor = Color.FromArgb(235,178,115), AutoSize = true, Margin = new Padding(0,12,0,0) }); var browse = new Button { Text = "Browse—", Width = 68, Height = 26, FlatStyle = FlatStyle.Flat, ForeColor = text, BackColor = Color.FromArgb(49,59,71) }; browse.Click += (_,_) => { using var d = new OpenFileDialog { Filter = "Finder executable|*.exe", FileName = exe.Text }; if (d.ShowDialog(this)==DialogResult.OK) exe.Text=d.FileName; }; var execRow = flow.Controls[1] as Panel; execRow?.Controls.Add(browse); browse.Location = new Point(212,23); return box; }
    void AddRow(FlowLayoutPanel f,string caption,Control input,int width=280) { var row = new Panel { Width=300,Height=57,Margin=new Padding(0,4,0,0) }; var label=new Label {Text=caption, ForeColor=muted,AutoSize=true,Location=new Point(0,0)}; input.Location=new Point(0,23); input.Width=width; input.BackColor=Color.FromArgb(35,43,54); input.ForeColor=text; if(input is TextBox tb) tb.BorderStyle=BorderStyle.FixedSingle; row.Controls.Add(label);row.Controls.Add(input); f.Controls.Add(row); }
    Control ResultsPanel() { var top=Box();top.Dock=DockStyle.Fill;var lay=new TableLayoutPanel{Dock=DockStyle.Fill,ColumnCount=2,RowCount=1,Padding=new Padding(10)};lay.ColumnStyles.Add(new ColumnStyle(SizeType.Percent,64));lay.ColumnStyles.Add(new ColumnStyle(SizeType.Percent,36));var left=new Panel{Dock=DockStyle.Fill,Padding=new Padding(0,25,10,0)};var lb=new Label{Text="TOP 20 VERIFIED ISLANDS",ForeColor=orange,AutoSize=true,Font=new Font("Segoe UI",9,FontStyle.Bold),Dock=DockStyle.Top};left.Controls.Add(grid);left.Controls.Add(lb);var right=new Panel{Dock=DockStyle.Fill,Padding=new Padding(8,25,0,0)};right.Controls.Add(preview);var actions=new FlowLayoutPanel{Dock=DockStyle.Bottom,Height=38};var copy=SmallButton("COPY SEED");copy.Click+=(_,_)=>CopySelected(1);var tp=SmallButton("COPY TELEPORT");tp.Click+=(_,_)=>CopyTeleport();actions.Controls.Add(copy);actions.Controls.Add(tp);left.Controls.Add(actions);lay.Controls.Add(left);lay.Controls.Add(right);top.Controls.Add(lay);return top; }    Button SmallButton(string s)=>new(){Text=s,AutoSize=true,FlatStyle=FlatStyle.Flat,BackColor=Color.FromArgb(43,52,64),ForeColor=text,Margin=new Padding(0,0,7,0)};
    Control LogPanel() { var p=Box();p.Dock=DockStyle.Fill;var label=new Label{Text="PROGRESS / SEARCH LOG",ForeColor=orange,AutoSize=true,Location=new Point(12,8),Font=new Font("Segoe UI",8,FontStyle.Bold)};log.Location=new Point(12,28);log.Size=new Size(1300,145);p.Controls.Add(log);p.Controls.Add(label);p.Resize+=(_,_)=>log.Size=new Size(p.ClientSize.Width-24,p.ClientSize.Height-36);return p; }
    void SetupGrid() { foreach(var x in new[]{("Blocks",100),("Seed",145),("Footprint",90),("X",60),("Y",60),("Z",60),("Teleport",160)})grid.Columns.Add(x.Item1,x.Item1);grid.ColumnHeadersDefaultCellStyle.BackColor=Color.FromArgb(34,42,53);grid.ColumnHeadersDefaultCellStyle.ForeColor=text;grid.DefaultCellStyle.BackColor=Color.FromArgb(19,24,32);grid.DefaultCellStyle.ForeColor=text;grid.DefaultCellStyle.SelectionBackColor=Color.FromArgb(89,58,35);grid.EnableHeadersVisualStyles=false;grid.SelectionChanged+=(_,_)=>ShowSelectedPreview(); }
    void ShowSelectedPreview(){if(grid.CurrentRow?.Tag is string path)preview.LoadMap(path);else preview.LoadMap(null);}
    void SelectBundledEngine(){if(exe.Text=="r125_island_finder.exe"||exe.Text.StartsWith("Backends\\",StringComparison.OrdinalIgnoreCase)){var folder=backend.SelectedIndex==1?"AMD-HIP":"CPU";exe.Text=Path.Combine("Backends",folder,"r125_island_finder.exe");}}
    void CopySelected(int col) { if(grid.CurrentRow is { } r) Clipboard.SetText(Convert.ToString(r.Cells[col].Value)??""); }
    void CopyTeleport(){if(grid.CurrentRow is { } r)Clipboard.SetText($"/tp {r.Cells[4].Value} {r.Cells[5].Value} {r.Cells[6].Value}");}
    async Task RunSearch()
    {
        if(cancellation!=null)return;
        // Keep bundled backend and engine in sync even if a ComboBox change
        // arrives while the form is still initializing or being resized.
        SelectBundledEngine();
        if(!long.TryParse(first.Text,NumberStyles.Integer,CultureInfo.InvariantCulture,out startSeed)||!ulong.TryParse(count.Text,out var batch)||batch==0||!int.TryParse(radius.Text,out var rad)||!ulong.TryParse(minBlocks.Text,out var min)||!int.TryParse(threads.Text,out var th)||!uint.TryParse(topologyMinimum.Text,out var topoMin)||!uint.TryParse(topologyRescue.Text,out var topoRescue)||!uint.TryParse(scoutMinimum.Text,out var scoutMin)||!int.TryParse(scoutBatch.Text,out var scoutN)||scoutN<1||scoutN>4096)
        {MessageBox.Show(this,"Check the seed, batch size, radius, minimum blocks, threads, and GPU settings.","Invalid search settings");return;}
        if(backend.SelectedIndex==1&&mode.SelectedIndex==1&&backend.SelectedItem?.ToString()!="AMD HIP"){MessageBox.Show(this,"This package provides CPU and AMD HIP only.","Backend unavailable");return;}
        if(mode.SelectedIndex==1&&backend.SelectedIndex==0){MessageBox.Show(this,"Record hunt requires AMD HIP. Choose AMD HIP or use CPU exhaustive mode.","Backend unavailable");return;}
        var engine=Path.GetFullPath(exe.Text,AppContext.BaseDirectory);var engineDir=Path.GetDirectoryName(engine)!;
        if(!File.Exists(engine)){MessageBox.Show(this,$"Finder executable not found:\n{engine}","Engine unavailable");return;}
        if(backend.SelectedIndex==1)
        {
            var dll=Path.Combine(engineDir,"r125_gpu_backend.dll");
            if(!File.Exists(dll)){MessageBox.Show(this,$"AMD HIP backend is missing:\n{dll}","AMD HIP unavailable");return;}
            if(!NativeLibrary.TryLoad("amdhip64_7.dll",out var hipRuntime)){MessageBox.Show(this,"AMD HIP runtime amdhip64_7.dll could not be loaded. Install AMD HIP SDK/runtime 7.1 and a compatible Radeon driver, then restart the GUI.","AMD HIP runtime unavailable");return;}
            NativeLibrary.Free(hipRuntime);
        }
        Directory.CreateDirectory(outputDir);screened=exact=0;elapsed.Restart();start.Enabled=false;stop.Enabled=true;status.Text="RUNNING";status.ForeColor=orange;cancellation=new();
        try
        {
            do
            {
                var batchSeed=startSeed;var csv=Path.Combine(outputDir,$"batch-{batchSeed}-{Guid.NewGuid():N}.csv");var workerCsv=csv+".inprogress";
                var args=new List<string>{batchSeed.ToString(CultureInfo.InvariantCulture),batch.ToString(),rad.ToString(),min.ToString(),"--threads",th.ToString(),"--top","20","--csv",workerCsv,"--quiet","--export-heightmaps"};
                if(backend.SelectedIndex==1)args.Add("--gpu-density");
                if(mode.SelectedIndex==1){args.Add("--record-hunt");args.Add("--scout-seeds");args.Add(scoutN.ToString());args.Add("--scout-min-high");args.Add(scoutMin.ToString());if(coarseTopology.Checked){args.Add("--record-coarse-topology");args.Add("--topology-min-component");args.Add(topoMin.ToString());args.Add("--topology-rescue-scout");args.Add(topoRescue.ToString());}}
                try{await RunBatch(engine,args,cancellation.Token);PromoteBatchOutput(workerCsv,csv);}
                catch{DiscardBatchOutput(workerCsv);throw;}
                LoadResults(csv);startSeed=unchecked(startSeed+(long)batch);first.Text=startSeed.ToString(CultureInfo.InvariantCulture);screened+=(long)Math.Min(batch,(ulong)long.MaxValue);screenedValue.Text=screened.ToString("N0");rateValue.Text=$"{(elapsed.Elapsed.TotalSeconds>0?screened/elapsed.Elapsed.TotalSeconds:0):N0} /s";
                if(!unlimited.Checked)break;
            } while(!cancellation.IsCancellationRequested);
        }
        catch(OperationCanceledException){Log("Stopped. Only completed batches are retained.");}
        catch(Exception ex){MessageBox.Show(this,ex.Message,"Search failed",MessageBoxButtons.OK,MessageBoxIcon.Error);}
        finally{elapsed.Stop();start.Enabled=true;stop.Enabled=false;status.Text="STOPPED";status.ForeColor=muted;cancellation.Dispose();cancellation=null;}
    }
    async Task RunBatch(string engine,List<string> args,CancellationToken ct)
    {
        var psi=new ProcessStartInfo(engine){WorkingDirectory=Path.GetDirectoryName(engine)!,UseShellExecute=false,RedirectStandardError=true,RedirectStandardOutput=true,CreateNoWindow=true};foreach(var a in args)psi.ArgumentList.Add(a);
        using var p=new Process{StartInfo=psi,EnableRaisingEvents=true};
        if(!p.Start())throw new InvalidOperationException("Could not start the finder process.");
        var errorOutput=new StringBuilder();var stdout=PumpStreamAsync(p.StandardOutput);var stderr=PumpStreamAsync(p.StandardError,errorOutput);
        try{await p.WaitForExitAsync(ct);}
        catch(OperationCanceledException){try{if(!p.HasExited)p.Kill(true);}catch{}await p.WaitForExitAsync();await Task.WhenAll(stdout,stderr);throw;}
        await Task.WhenAll(stdout,stderr);
        if(p.ExitCode!=0){var detail=errorOutput.ToString().Trim();throw new InvalidOperationException($"Finder exited with code {p.ExitCode}. The incomplete batch was not added to results."+(detail.Length==0?"":Environment.NewLine+detail));}
        if(errorOutput.Length>0)Log(errorOutput.ToString().TrimEnd());
    }
    async Task PumpStreamAsync(StreamReader stream,StringBuilder? errorOutput=null)
    {
        while(await stream.ReadLineAsync() is { } line){if(errorOutput is null){Log(line);Parse(line);}else errorOutput.AppendLine(line);}
    }    void Parse(string line){var m=Regex.Match(line,@"exact candidates=(\d+)");if(m.Success&&long.TryParse(m.Groups[1].Value,out var n)){exact+=n;verifiedValue.Text=exact.ToString("N0");}else if(mode.SelectedIndex==0){var done=Regex.Match(line,@"Completed (\d+) seeds");if(done.Success&&long.TryParse(done.Groups[1].Value,out var count)){exact+=count;verifiedValue.Text=exact.ToString("N0");}}var b=Regex.Match(line,@"blocks=(\d+)");if(b.Success&&ulong.TryParse(b.Groups[1].Value,out var v)){ulong.TryParse(bestValue.Text,NumberStyles.Number,CultureInfo.InvariantCulture,out var old);if(v>old)bestValue.Text=v.ToString("N0");}}
    void PromoteBatchOutput(string stagingCsv,string completedCsv)
    {
        if(!File.Exists(stagingCsv))throw new InvalidOperationException("Finder exited successfully without producing its batch CSV.");
        File.Move(stagingCsv,completedCsv);
        var checkpoint=stagingCsv+".checkpoint";
        if(File.Exists(checkpoint))File.Move(checkpoint,completedCsv+".checkpoint");
        foreach(var preview in Directory.EnumerateFiles(outputDir,Path.GetFileName(stagingCsv)+".preview.*.csv"))
            File.Move(preview,completedCsv+preview[stagingCsv.Length..]);
    }
    void DiscardBatchOutput(string stagingCsv)
    {
        foreach(var path in Directory.EnumerateFiles(outputDir,Path.GetFileName(stagingCsv)+"*"))
            try{File.Delete(path);}catch{}
    }
    void LoadExistingResults(){if(!Directory.Exists(outputDir))return;foreach(var file in Directory.EnumerateFiles(outputDir,"batch-*.csv"))LoadResults(file);}
    void LoadResults(string file){if(!File.Exists(file))return;foreach(var l in File.ReadLines(file).Skip(1)){var c=l.Split(',');if(c.Length<19)continue;var map=file+".preview."+c[1]+"."+c[16]+"."+c[17]+"."+c[18]+".csv";var row=new[]{c[2],c[1],c[9],c[3],c[4],c[5],$"{c[12]} {c[13]} {c[14]}",map};if(!results.Any(x=>x[1]==row[1]&&x[3]==row[3]&&x[4]==row[4]&&x[5]==row[5]))results.Add(row);}grid.Rows.Clear();foreach(var r in results.OrderByDescending(x=>ulong.TryParse(x[0],out var n)?n:0).Take(20)){var i=grid.Rows.Add(r.Take(7).ToArray());grid.Rows[i].Tag=r[7];}if(grid.Rows.Count>0)grid.CurrentCell=grid.Rows[0].Cells[0];if(results.Count>0){var best=results.OrderByDescending(x=>ulong.TryParse(x[0],out var n)?n:0).First();bestValue.Text=ulong.TryParse(best[0],out var b)?b.ToString("N0"):best[0];}}
    void Log(string s){if(IsDisposed)return;if(InvokeRequired){BeginInvoke(()=>Log(s));return;}log.AppendText(s+Environment.NewLine);log.SelectionStart=log.TextLength;log.ScrollToCaret();}
}

internal sealed class HeightPreview : Panel
{
    readonly List<(int X,int Z,int Y)> columns = new();
    public string Message { get; set; } = "No verified island selected.";
    public HeightPreview() { DoubleBuffered = true; BackColor = Color.FromArgb(18,23,31); }
    public void LoadMap(string? path)
    {
        columns.Clear();
        if (path is not null && File.Exists(path))
        {
            foreach (var line in File.ReadLines(path).Skip(1))
            {
                var c=line.Split(',');
                if(c.Length==3&&int.TryParse(c[0],out var x)&&int.TryParse(c[1],out var z)&&int.TryParse(c[2],out var y))columns.Add((x,z,y));
            }
        }
        Message=columns.Count>0?$"VERIFIED HEIGHT MAP  •  {columns.Count:N0} COLUMNS":"Verified island height map is not available for this result.";
        Invalidate();
    }
    protected override void OnPaint(PaintEventArgs e)
    {
        base.OnPaint(e);e.Graphics.Clear(BackColor);
        using var title=new Font("Segoe UI",9,FontStyle.Bold);using var brush=new SolidBrush(Color.FromArgb(244,139,54));
        e.Graphics.DrawString(Message,title,brush,new PointF(14,12));
        if(columns.Count==0){using var b=new SolidBrush(Color.FromArgb(139,151,166));using var f=new Font("Segoe UI",9);var sz=e.Graphics.MeasureString("Run with height map export enabled to preview verified terrain.",f);e.Graphics.DrawString("Run with height map export enabled to preview verified terrain.",f,b,new PointF(Math.Max(12,(Width-sz.Width)/2),Math.Max(50,(Height-sz.Height)/2)));return;}
        var minX=columns.Min(p=>p.X);var maxX=columns.Max(p=>p.X);var minZ=columns.Min(p=>p.Z);var maxZ=columns.Max(p=>p.Z);var minY=columns.Min(p=>p.Y);var maxY=columns.Max(p=>p.Y);
        float scale=Math.Max(1,Math.Min((Width-36f)/Math.Max(1,maxX-minX+1),(Height-62f)/Math.Max(1,maxZ-minZ+1)));float w=(maxX-minX+1)*scale,h=(maxZ-minZ+1)*scale;float ox=(Width-w)/2,oy=40+(Height-48-h)/2;
        foreach(var p in columns){float t=maxY==minY?0.55f:(p.Y-minY)/(float)(maxY-minY);var c=Color.FromArgb(35+(int)(210*t),76+(int)(91*t),82+(int)(25*(1-t)));using var cell=new SolidBrush(c);e.Graphics.FillRectangle(cell,ox+(p.X-minX)*scale,oy+(p.Z-minZ)*scale,Math.Max(1,scale),Math.Max(1,scale));}
        using var foot=new SolidBrush(Color.FromArgb(139,151,166));using var ff=new Font("Segoe UI",8);e.Graphics.DrawString($"Top Y {minY}–{maxY}   •   X {minX}…{maxX}   •   Z {minZ}…{maxZ}",ff,foot,12,Height-22);
    }
}
