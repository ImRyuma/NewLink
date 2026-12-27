// Reads made-up packets the way NewLink's driver writes them (StreamServer::SendFace); run by build.ps1 -Test.
using System;
using VRCFaceTracking.Core.Params.Data;
using VRCFaceTracking.Core.Params.Expressions;

namespace NewLinkVRCFT
{
    internal static class NewLinkModuleTest
    {
        private static FaceExtras Read(uint source, uint flags)
        {
            var packet = new byte[896];
            BitConverter.GetBytes(FaceExtras.Magic).CopyTo(packet, FaceExtras.Offset);
            BitConverter.GetBytes(source).CopyTo(packet, FaceExtras.Offset + 4);
            BitConverter.GetBytes(flags).CopyTo(packet, FaceExtras.Offset + 8);
            return FaceReceiver.ReadExtras(packet, 0);
        }

        private static int Main()
        {
            int failed = 0;
            void Check(bool ok, string what) { if (!ok) { failed++; Console.WriteLine("FAIL " + what); } }
            const uint valid = 1u, both = FaceExtras.FlagHasFace | FaceExtras.FlagHasEyes;

            var e = Read(FaceExtras.SourceHtc, valid | both | FaceExtras.FlagEyeWeights);
            Check(e.Source == FaceExtras.SourceHtc && e.HasEyes && e.HasFace, "HTC packet recognised");
            Check(e.EyeWeightsValid && !e.LipWeightsValid, "HTC eye tracker alone");
            e = Read(FaceExtras.SourceHtc, valid | both | FaceExtras.FlagLipWeights);
            Check(!e.EyeWeightsValid && e.LipWeightsValid, "HTC lip tracker alone");
            e = Read(FaceExtras.SourceMeta, valid | FaceExtras.FlagHasEyes | FaceExtras.FlagEyeDir);
            Check(e.EyeDirValid && e.HasEyes && !e.HasFace, "Meta eyes only");
            e = FaceReceiver.ReadExtras(new byte[896], 0);
            Check(e.Source == FaceExtras.SourcePico && e.HasEyes && e.HasFace, "PICO packet without NewLink's fields");

            var eye = new UnifiedEyeData();
            Mapping.NeutralPupils(eye);
            for (int i = 0; i < 2; i++) Check(Math.Abs(eye.Combined().PupilDiameter_MM - 0.5f) < 1e-3f, "pupils half dilated");
            var weights = new float[P.Count];
            weights[M.TongueOut] = 0.8f;
            var shapes = new UnifiedExpressionShape[(int)UnifiedExpressions.Max + 1];
            MetaMapping.FaceShapes(weights, shapes);
            Check(shapes[(int)UnifiedExpressions.TongueOut].Weight == 0.8f, "Meta tongue out");

            Console.WriteLine(failed == 0 ? "module test: all passed" : "module test: " + failed + " failed");
            return failed;
        }
    }
}
