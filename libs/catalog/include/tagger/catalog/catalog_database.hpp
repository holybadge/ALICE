#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "tagger/inference/embedding_engine.hpp"
#include "tagger/inference/inference_runtime.hpp"
#include "tagger/inference/prediction_postprocessor.hpp"

struct sqlite3;

namespace tagger::catalog {

struct Collection {
  std::int64_t id = 0;
  std::string uuid;
  std::string name;
  std::int64_t createdAt = 0;
  std::int64_t updatedAt = 0;
  std::size_t imageCount = 0;
  std::optional<std::string> coverImageUuid;
  // listCollections also exposes the automatic choice for cover editing.
  std::optional<std::string> automaticCoverImageUuid;
  bool hasExplicitCover = false;
};

struct SavedQuery {
  std::int64_t id = 0;
  std::string uuid;
  std::string name;
  int queryVersion = 1;
  std::string queryJson;
  std::int64_t createdAt = 0;
  std::int64_t updatedAt = 0;
};

struct CollectionDeletionResult {
  std::size_t removedImageCount = 0;
  std::size_t deletedSavedQueryCount = 0;
  std::size_t deletedImageCount = 0;
};

struct ModelImportIdentity {
  std::string vocabularyUuid;
  std::string modelUuid;
  std::vector<std::string> tagUuids;
  std::string artifactPrecision;
  std::int64_t createdAt = 0;
};

struct ImportedModel {
  std::int64_t vocabularyId = 0;
  std::int64_t modelId = 0;
  std::size_t tagCount = 0;
  bool reused = false;
};

enum class CatalogInferenceBackend {
  onnxCpu,
  onnxCuda,
  windowsMl,
  tensorRt,
  remote,
};

[[nodiscard]] CatalogInferenceBackend catalogBackend(
    inference::InferenceBackend backend);

struct SuccessfulInferenceResult {
  std::string runUuid;
  std::string imageUuid;
  std::string modelUuid;
  CatalogInferenceBackend backend = CatalogInferenceBackend::onnxCpu;
  std::vector<std::string> observationUuids;
  inference::SelectedPredictions predictions;
  std::optional<std::string> remoteRequestId;
  std::int64_t startedAt = 0;
  std::int64_t completedAt = 0;
  std::int64_t createdAt = 0;
};

struct PersistedInferenceResult {
  std::int64_t runId = 0;
  std::size_t observationCount = 0;
};

struct SuccessfulCatalogInferenceItem {
  std::string executionUuid;
  std::size_t ordinal = 0;
  SuccessfulInferenceResult inference;
  std::vector<inference::TagIndex> displayTagIndices;
};

struct FailedCatalogInferenceItem {
  std::string executionUuid;
  std::size_t ordinal = 0;
  std::string errorCode;
  bool retryable = false;
  std::int64_t completedAt = 0;
};

enum class InferenceExecutionStatus {
  awaitingUpload,
  queued,
  running,
  succeeded,
  failed,
  cancelled,
};

enum class InferenceExecutionItemStatus {
  pending,
  ready,
  running,
  succeeded,
  failed,
  cancelled,
};

enum class InferenceExecutionInputKind {
  upload,
  catalog,
};

struct NewInferenceExecutionItem {
  std::string clientImageUuid;
  InferenceExecutionInputKind inputKind = InferenceExecutionInputKind::upload;
  std::string encoding;
  std::uint64_t byteLength = 0;
  std::string sha256;
  std::string sourceKey;
  std::string sourceIdentity;
  InferenceExecutionItemStatus status = InferenceExecutionItemStatus::pending;
};

struct NewInferenceExecution {
  std::string uuid;
  std::string ownerId;
  std::string requestUuid;
  std::string requestHash;
  inference::InferenceModelIdentity model;
  std::vector<NewInferenceExecutionItem> items;
  std::int64_t createdAt = 0;
  std::int64_t expiresAt = 0;
};

struct InferenceExecutionItemRecord {
  std::size_t ordinal = 0;
  NewInferenceExecutionItem input;
};

struct PersistedInferenceExecutionTag {
  std::size_t tagIndex = 0;
  std::string name;
  int category = 0;
  float confidence = 0.0F;
};

struct PersistedInferenceExecutionItemResult {
  std::size_t ordinal = 0;
  std::string clientImageUuid;
  InferenceExecutionItemStatus status = InferenceExecutionItemStatus::pending;
  std::optional<std::string> backend;
  std::optional<std::int64_t> completedAt;
  std::vector<PersistedInferenceExecutionTag> tags;
  std::vector<PersistedInferenceExecutionTag> displayTags;
  std::optional<std::string> errorCode;
  std::optional<bool> retryable;
};

struct PersistedInferenceExecutionResultPage {
  std::vector<PersistedInferenceExecutionItemResult> items;
  std::optional<std::size_t> nextOrdinal;
};

struct InferenceExecutionRecord {
  std::int64_t id = 0;
  std::string uuid;
  std::string ownerId;
  std::string requestUuid;
  std::string requestHash;
  inference::InferenceModelIdentity model;
  InferenceExecutionStatus status = InferenceExecutionStatus::awaitingUpload;
  std::int64_t createdAt = 0;
  std::int64_t updatedAt = 0;
  std::optional<std::int64_t> completedAt;
  std::int64_t expiresAt = 0;
  std::vector<InferenceExecutionItemRecord> items;
  bool reused = false;
};

enum class ManualTagDecision {
  accepted,
  rejected,
  remove,
};

[[nodiscard]] std::string normalizedTagName(std::string_view name);

struct TagSearchResult {
  std::string uuid;
  std::string name;
  int category = 0;
  std::uint64_t sourceCount = 0;
};

struct EffectiveImageTag {
  std::string uuid;
  std::string name;
  int category = 0;
  std::optional<double> confidence;
  std::string source;
};

struct ManualImageTagDecision {
  std::string uuid;
  std::string name;
  int category = 0;
  ManualTagDecision state = ManualTagDecision::accepted;
};

struct ImageCollectionReference {
  std::string uuid;
  std::string name;
};

struct ImageTagDetails {
  std::string imageUuid;
  std::string pixelFormat;
  std::vector<ImageCollectionReference> collections;
  std::vector<EffectiveImageTag> effectiveTags;
  std::vector<ManualImageTagDecision> manualDecisions;
};

struct ManualTagBatch {
  std::vector<std::string> imageUuids;
  std::vector<std::string> tagUuids;
  ManualTagDecision decision = ManualTagDecision::accepted;
  std::int64_t updatedAt = 0;
};

struct ManualTagBatchResult {
  std::size_t imageCount = 0;
  std::size_t tagCount = 0;
  std::size_t pairCount = 0;
};

enum class FilenameMatch {
  exact,
  prefix,
  substring,
};

enum class ImageOrientation {
  landscape,
  portrait,
  square,
};

enum class CatalogSortField {
  importedAt,
  modifiedAt,
  filename,
  width,
  height,
  fileSize,
  tagConfidence,
  hue,
  lightness,
  random,
  colorSimilarity,
  colorWeight,
};

enum class SortDirection {
  ascending,
  descending,
};

struct FilenameFilter {
  FilenameMatch match = FilenameMatch::substring;
  std::string normalizedValue;
  std::vector<std::string> extensions;
};

struct TagFilter {
  std::vector<std::string> all;
  std::vector<std::string> any;
  std::vector<std::string> none;
  std::optional<double> minimumConfidence;
  std::vector<std::string> sources;
};

struct ColorSimilarityFilter {
  std::uint32_t rgb = 0;
  double tolerance = 0.1;
};

struct DominantColorTerm {
  // Exactly one of bucket and rgb must be set.
  std::optional<int> bucket;
  std::optional<std::uint32_t> rgb;
  double tolerance = 0.1;
};

struct DominantColorFilter {
  std::vector<DominantColorTerm> all;
  std::vector<DominantColorTerm> any;
  std::vector<DominantColorTerm> none;
};

struct CatalogImageQuery {
  std::optional<std::string> collectionUuid;
  std::optional<FilenameFilter> filename;
  std::optional<std::string> textQuery;
  TagFilter tags;
  std::optional<std::uint32_t> minimumWidth;
  std::optional<std::uint32_t> maximumWidth;
  std::optional<std::uint32_t> minimumHeight;
  std::optional<std::uint32_t> maximumHeight;
  std::optional<ImageOrientation> orientation;
  std::vector<int> colorBuckets;
  std::optional<ColorSimilarityFilter> colorSimilarity;
  DominantColorFilter colors;
  std::optional<double> minimumHue;
  std::optional<double> maximumHue;
  std::optional<double> minimumLightness;
  std::optional<double> maximumLightness;
  std::optional<double> minimumSaturation;
  std::optional<double> maximumSaturation;
  std::optional<double> minimumTransparentRatio;
  std::optional<std::int64_t> modifiedAfter;
  std::optional<std::int64_t> modifiedBefore;
  std::optional<bool> hasAlpha;
  std::optional<bool> animated;
  std::optional<bool> favorite;
  std::optional<std::uint32_t> minimumRating;
  std::optional<std::uint32_t> maximumRating;
  std::optional<bool> hasNote;
  std::optional<bool> hasGenerationMetadata;
  std::optional<std::string> generator;
  std::vector<std::string> availability;
  std::vector<std::string> duplicateStatuses;
  CatalogSortField sortField = CatalogSortField::importedAt;
  std::optional<std::string> sortTagUuid;
  SortDirection sortDirection = SortDirection::descending;
  std::size_t limit = 100;
};

struct CatalogQueryCursor {
  std::int64_t snapshotImportedAt = 0;
  std::int64_t snapshotImageId = 0;
  std::optional<std::int64_t> integerSortValue;
  std::optional<double> realSortValue;
  std::optional<std::string> textSortValue;
  std::int64_t imageId = 0;
};

// One visually dominant color of an image, extracted by saliency-weighted
// clustering of the decoded pixels.  `weight` is the share of opaque sampled
// pixels covered by the color; ranks are stable 0-based ordering where 0 is
// the primary dominant color.
struct ColorSwatch {
  int rank = 0;
  double weight = 0.0;
  double oklabL = 0.0;
  double oklabA = 0.0;
  double oklabB = 0.0;
  std::optional<int> colorBucket;
  std::uint32_t rgb = 0;
};

struct CatalogImageSummary {
  std::int64_t id = 0;
  std::string uuid;
  std::filesystem::path normalizedPath;
  std::string displayName;
  std::string normalizedName;
  std::optional<std::uint64_t> fileSize;
  std::optional<std::uint32_t> width;
  std::optional<std::uint32_t> height;
  std::optional<std::int64_t> modifiedAt;
  std::optional<std::int64_t> createdAt;
  std::optional<std::string> mimeType;
  std::optional<double> tagConfidence;
  std::int64_t importedAt = 0;
  std::optional<int> colorBucket;
  std::optional<double> hue;
  std::optional<double> saturation;
  std::optional<double> lightness;
  std::optional<double> transparentRatio;
  std::optional<std::uint32_t> primaryRgb;
  std::vector<ColorSwatch> dominantColors;
  bool favorite = false;
  std::optional<int> rating;
  std::string note;
  std::string availability;
};

struct ImageUserAttributes {
  std::string imageUuid;
  bool favorite = false;
  std::optional<int> rating;
  std::string note;
  std::int64_t updatedAt = 0;
};

struct ImageGenerationMetadata {
  std::string imageUuid;
  std::string generator;  // "a1111" | "comfyui" | "novelai" | "other"
  std::string positivePrompt;
  std::string negativePrompt;
  std::string modelName;
  std::string sampler;
  std::string seed;
  std::optional<int> steps;
  std::optional<double> cfgScale;
  std::string rawJson;
  std::int64_t updatedAt = 0;
};

struct CatalogImagePage {
  std::vector<CatalogImageSummary> items;
  std::int64_t snapshotImportedAt = 0;
  std::int64_t snapshotImageId = 0;
  std::optional<CatalogQueryCursor> nextCursor;
  std::optional<std::uint64_t> totalCount;
};

struct ImageFingerprint {
  std::string imageUuid;
  std::string exactHashAlgorithm;
  std::vector<std::uint8_t> contentHash;
  std::optional<std::uint64_t> perceptualHash;
  std::optional<std::uint64_t> differenceHash;
  std::optional<std::uint64_t> centerPerceptualHash;
  int analysisVersion = 0;
  std::int64_t updatedAt = 0;
  std::optional<std::uint64_t> sourceFileSize;
  std::optional<std::int64_t> sourceModifiedAt;
  std::optional<double> mean;
  std::optional<double> deviation;
};

struct FingerprintHit {
  std::string imageUuid;
  bool sameContentHash;
  int differingBits;
};

struct FingerprintSearch {
  bool referenceIndexed = false;
  std::size_t compared = 0;
  std::vector<FingerprintHit> hits;
};

struct DuplicateImageMatch {
  std::string imageUuid;
  std::optional<double> distance;
};

enum class DuplicateGroupStatus {
  candidate,
  confirmed,
  ignored,
};

struct NewDuplicateGroup {
  std::string uuid;
  std::string algorithm;
  int algorithmVersion = 0;
  std::vector<DuplicateImageMatch> members;
  std::optional<std::string> canonicalImageUuid;
  std::int64_t createdAt = 0;
};

struct DuplicateGroup {
  std::int64_t id = 0;
  std::string uuid;
  std::string algorithm;
  int algorithmVersion = 0;
  DuplicateGroupStatus status = DuplicateGroupStatus::candidate;
  std::optional<std::string> canonicalImageUuid;
  std::vector<DuplicateImageMatch> members;
  std::int64_t createdAt = 0;
  std::int64_t updatedAt = 0;
};

struct ImageEmbeddingInput {
  std::string imageUuid;
  std::string modelId;
  std::string modelRevision;
  inference::EmbeddingQuantization quantization =
      inference::EmbeddingQuantization::fp16;
  std::size_t dimension = 0;
  std::vector<std::uint8_t> vectorBlob;
  float scale = 1.0F;
  float l2Norm = 1.0F;
  std::int64_t updatedAt = 0;
};

struct ImageEmbeddingRecord {
  std::int64_t imageId = 0;
  std::string imageUuid;
  std::string modelId;
  std::string modelRevision;
  inference::EmbeddingQuantization quantization =
      inference::EmbeddingQuantization::fp16;
  std::size_t dimension = 0;
  std::vector<std::uint8_t> vectorBlob;
  float scale = 1.0F;
  float l2Norm = 1.0F;
  std::int64_t createdAt = 0;
  std::int64_t updatedAt = 0;
};

struct MissingEmbeddingCursor {
  std::int64_t importedAt = 0;
  std::int64_t imageRowId = 0;
};

struct MissingEmbeddingPage {
  std::vector<std::string> imageUuids;
  std::optional<MissingEmbeddingCursor> nextCursor;
};

struct EmbeddingModelSummary {
  std::string modelId;
  std::string modelRevision;
  std::size_t dimension = 0;
  inference::EmbeddingQuantization quantization =
      inference::EmbeddingQuantization::fp16;
  std::uint64_t imageCount = 0;
  std::int64_t updatedAt = 0;
};

struct SemanticSearchRequest {
  std::string modelId;
  std::string modelRevision;
  std::vector<float> queryVector;
  std::optional<CatalogImageQuery> filter;
  std::vector<std::string> excludeImageUuids;
  std::optional<double> minimumScore;
  std::size_t limit = 50;
};

struct SemanticSearchHit {
  CatalogImageSummary image;
  double score = 0.0;
};

struct SemanticSearchResult {
  std::vector<SemanticSearchHit> hits;
  std::uint64_t scannedCount = 0;
  std::uint64_t totalIndexedCount = 0;
};

struct SemanticClusterMember {
  std::string imageUuid;
  double similarity = 1.0;
};

struct SemanticCluster {
  std::string anchorImageUuid;
  std::vector<SemanticClusterMember> members;
  double averageSimilarity = 0.0;
};

inline constexpr std::size_t kDefaultMaxSemanticClusterCandidates = 4000;
inline constexpr std::size_t kMaxSemanticClusterCandidatesCap = 10000;

class SemanticClusterScopeTooLarge final : public std::runtime_error {
 public:
  SemanticClusterScopeTooLarge(std::size_t candidateCount,
                               std::size_t maxCandidateCount)
      : std::runtime_error(
            "semantic clustering candidate count (" +
            std::to_string(candidateCount) +
            ") exceeds synchronous limit (" +
            std::to_string(maxCandidateCount) +
            "); filter to a smaller collection and try again"),
        candidateCount_(candidateCount),
        maxCandidateCount_(maxCandidateCount) {}

  [[nodiscard]] std::size_t candidateCount() const noexcept {
    return candidateCount_;
  }
  [[nodiscard]] std::size_t maxCandidateCount() const noexcept {
    return maxCandidateCount_;
  }

 private:
  std::size_t candidateCount_ = 0;
  std::size_t maxCandidateCount_ = 0;
};

struct SemanticClusterRequest {
  std::string modelId;
  std::string modelRevision;
  std::optional<std::string> collectionUuid;
  double minimumSimilarity = 0.90;
  std::size_t maxGroupSize = 20;
  std::size_t limit = 100;
  std::size_t maxCandidateCount = kDefaultMaxSemanticClusterCandidates;
  bool excludeExactDuplicates = true;
  bool respectDuplicateExclusions = true;
};

enum class JobStatus {
  queued,
  running,
  paused,
  succeeded,
  failed,
  cancelled,
};

struct NewJob {
  std::string uuid;
  std::string type;
  int priority = 0;
  std::uint64_t total = 0;
  int payloadVersion = 1;
  std::string payloadJson;
  std::int64_t createdAt = 0;
};

struct Job {
  std::int64_t id = 0;
  std::string uuid;
  std::string type;
  JobStatus status = JobStatus::queued;
  int priority = 0;
  std::uint64_t completed = 0;
  std::uint64_t total = 0;
  int payloadVersion = 1;
  std::string payloadJson;
  std::optional<std::string> errorCode;
  std::optional<std::string> errorMessage;
  std::int64_t createdAt = 0;
  std::optional<std::int64_t> startedAt;
  std::int64_t updatedAt = 0;
  std::optional<std::int64_t> completedAt;
};

struct DesktopImageAssetReference {
  std::string imageUuid;
  std::string assetUuid;
  std::filesystem::path normalizedPath;
  std::optional<std::uint64_t> fileSize;
  std::optional<std::int64_t> modifiedAt;
  std::size_t assetCount = 0;
};

struct DesktopImageAvailabilityState {
  std::string imageUuid;
  std::filesystem::path normalizedPath;
  std::string availability;
  bool assetsMatch = true;
};

struct DesktopImageAvailabilityUpdate {
  std::string imageUuid;
  std::string availability;
};

struct PathRelinkSample {
  std::string imageUuid;
  std::string oldPath;
  std::string newPath;
  bool targetExists = false;
};

struct PathRelinkResult {
  std::size_t matchedCount = 0;
  std::size_t updatedCount = 0;
  std::size_t conflictCount = 0;
  std::size_t existingTargetCount = 0;
  std::size_t missingTargetCount = 0;
  bool dryRun = true;
  std::vector<PathRelinkSample> samples;
};

struct DesktopImageImportResult {
  std::int64_t imageId = 0;
  std::string imageUuid;
  bool created = false;
  bool membershipAdded = false;
};

inline constexpr int kDesktopImageAnalysisVersion = 1;
inline constexpr int kDesktopImageColorAnalysisVersion = 1;

// Independent of images.analysis_version, which is also used by fingerprints.
// Native clock epoch and precision are encoded; another platform safely redecodes.
[[nodiscard]] std::string desktopImageAnalysisSourceIdentity(
    std::uint64_t size, std::filesystem::file_time_type modified);

// A read snapshot, revalidated inside the import transaction before reuse.
// It is deliberately insufficient to create a new image without decoding.
struct DesktopImageReuseSnapshot {
  std::int64_t imageId = 0;
  std::string imageUuid;
  std::string assetUuid;
  std::filesystem::path normalizedPath;
  std::uint64_t fileSize = 0;
  std::int64_t modifiedAt = 0;
  std::int64_t imageUpdatedAt = 0;
  std::int64_t assetUpdatedAt = 0;
  std::string displayName;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::string sourceAnalysisIdentity;
  bool operator==(const DesktopImageReuseSnapshot&) const = default;
};

class DesktopImageReuseInvalidated : public std::runtime_error {
 public:
  DesktopImageReuseInvalidated()
      : std::runtime_error("desktop image source or reuse snapshot changed") {}
};

struct NewImageAsset {
  std::string imageUuid;
  std::string assetUuid;
  std::string providerAssetId;
  std::filesystem::path normalizedPath;
  std::string displayName;
  std::string normalizedName;
  std::optional<std::string> extension;
  std::optional<std::string> mimeType;
  std::optional<std::uint64_t> fileSize;
  std::optional<std::uint32_t> width;
  std::optional<std::uint32_t> height;
  std::optional<std::int64_t> modifiedAt;
  std::uint8_t orientation = 1;
  bool hasAlpha = false;
  bool animated = false;
  std::int64_t importedAt = 0;
  // Primary (rank-0) dominant color attributes stored as scalar columns for
  // sorting and range filters; full palette lives in dominantColors.
  std::optional<double> primaryOklabL;
  std::optional<double> primaryOklabA;
  std::optional<double> primaryOklabB;
  std::optional<double> hue;
  std::optional<double> saturation;
  std::optional<double> lightness;
  std::optional<int> colorBucket;
  std::optional<double> transparentRatio;
  std::vector<ColorSwatch> dominantColors;
  std::optional<DesktopImageReuseSnapshot> reuseSnapshot;
  // Set only after complete decode and analysis of this exact source identity.
  std::optional<std::string> sourceAnalysisIdentity;
};

enum class CatalogInspectionStatus {
  ok,
  invalidPath,
  missing,
  unsafeSymlink,
  notAFile,
  unreadable,
  walUnreadable,
  journalUnreadable,
  uninitialized,
  invalidSchema,
  needsMigration,
  schemaTooNew,
};

struct CatalogTaggingModelCoverage {
  std::string modelId;
  std::string revision;
  std::uint64_t activeImageCount = 0;
};

struct CatalogEmbeddingModelCoverage {
  std::string modelId;
  std::string modelRevision;
  std::size_t dimension = 0;
  std::size_t maxDimension = 0;
  bool hasDimensionMismatch = false;
  inference::EmbeddingQuantization quantization =
      inference::EmbeddingQuantization::fp16;
  std::uint64_t imageCount = 0;
  std::int64_t updatedAt = 0;
};

struct CatalogInspectionOptions {
  // When false (default), inspection is strictly immutable: it refuses to open
  // catalogs with any -wal, -shm, or -journal sidecar so SQLite never creates
  // or modifies sidecars.
  // When true, inspection may open a live WAL catalog when BOTH -wal and -shm
  // already exist (and no -journal exists), using SQLITE_OPEN_READONLY,
  // SQLITE_DBCONFIG_NO_CKPT_ON_CLOSE, and PRAGMA query_only=ON. Because SQLite's
  // WAL reader maps -shm (and may recreate -shm in a writable directory if a
  // concurrent writer closes between preflight and SQLite open), allowLiveWal
  // is SQL-read-only but NOT strictly filesystem-immutable.
  bool allowLiveWal = false;
};

struct CatalogInspection {
  std::filesystem::path path;
  CatalogInspectionStatus status = CatalogInspectionStatus::missing;
  std::string errorMessage;
  // "immutable", "live_wal_readonly", or empty when not opened.
  std::string readMode;
  bool strictlyImmutable = true;
  bool exists = false;
  bool isRegularFile = false;
  bool isSymlink = false;
  bool parentIsSymlink = false;
  bool ancestorIsSymlink = false;
  std::uint64_t fileSizeBytes = 0;
  bool walExists = false;
  std::uint64_t walSizeBytes = 0;
  bool shmExists = false;
  bool journalExists = false;
  std::uint64_t journalSizeBytes = 0;
  int schemaVersion = 0;
  int expectedSchemaVersion = 10;
  std::uint64_t imageCount = 0;
  std::uint64_t availableImageCount = 0;
  std::uint64_t missingImageCount = 0;
  std::uint64_t collectionCount = 0;
  std::uint64_t taggedImageCount = 0;
  std::vector<CatalogTaggingModelCoverage> taggingModels;
  std::vector<CatalogEmbeddingModelCoverage> embeddingModels;
};

class CatalogDatabase {
 public:
  static constexpr int kCurrentSchemaVersion = 10;

  static CatalogDatabase open(const std::filesystem::path& path);
  // Read-only inspection for diagnostics: never creates the catalog or parent
  // directories, never runs migrations, and never writes SQL data. By default
  // (allowLiveWal=false), opens only cleanly closed catalogs in SQLite
  // immutable=1 mode, fails closed on any -wal, -shm, or -journal sidecar, and
  // rechecks sidecars and main-file stability after reading so zero files or
  // sidecars are created or modified. Reliable immutable inspection requires
  // the catalog to remain quiescent throughout the operation; preflight and
  // postflight probes detect sidecar or file changes but cannot provide atomic
  // exclusion against concurrent writers. With allowLiveWal=true, live WAL
  // catalogs with existing -wal and -shm may be opened SQL-read-only
  // (strictlyImmutable=false; see CatalogInspectionOptions).
  [[nodiscard]] static CatalogInspection inspectReadOnly(
      const std::filesystem::path& path,
      const CatalogInspectionOptions& options = {});
  ~CatalogDatabase();

  CatalogDatabase(const CatalogDatabase&) = delete;
  CatalogDatabase& operator=(const CatalogDatabase&) = delete;
  CatalogDatabase(CatalogDatabase&&) noexcept;
  CatalogDatabase& operator=(CatalogDatabase&&) noexcept;

  [[nodiscard]] const std::filesystem::path& path() const noexcept;
  [[nodiscard]] int schemaVersion() const;
  [[nodiscard]] std::string journalMode() const;
  [[nodiscard]] bool foreignKeysEnabled() const;
  void backupTo(const std::filesystem::path& destination) const;

  [[nodiscard]] Collection createCollection(std::string uuid, std::string name,
                                            std::int64_t now);
  [[nodiscard]] Collection renameCollection(std::string_view uuid,
                                            std::string name,
                                            std::int64_t updatedAt);
  [[nodiscard]] Collection setCollectionCover(
      std::string_view uuid, std::optional<std::string_view> imageUuid,
      std::int64_t updatedAt);
  [[nodiscard]] CollectionDeletionResult deleteCollection(
      std::string_view uuid);
  [[nodiscard]] std::vector<Collection> listCollections() const;
  [[nodiscard]] SavedQuery createSavedQuery(std::string uuid, std::string name,
                                            int queryVersion,
                                            std::string queryJson,
                                            std::int64_t createdAt);
  [[nodiscard]] std::vector<SavedQuery> listSavedQueries() const;
  [[nodiscard]] SavedQuery renameSavedQuery(std::string_view uuid,
                                            std::string name,
                                            std::int64_t updatedAt);
  void deleteSavedQuery(std::string_view uuid);
  [[nodiscard]] std::int64_t addDesktopImageAsset(
      const NewImageAsset& image,
      std::optional<std::string_view> collectionUuid = std::nullopt);
  [[nodiscard]] DesktopImageImportResult importDesktopImageAsset(
      const NewImageAsset& image,
      std::optional<std::string_view> collectionUuid = std::nullopt);
  [[nodiscard]] std::vector<DesktopImageImportResult> importDesktopImageAssets(
      const std::vector<NewImageAsset>& images,
      std::optional<std::string_view> collectionUuid = std::nullopt);
  [[nodiscard]] std::vector<std::optional<DesktopImageReuseSnapshot>>
  findReusableDesktopImages(
      const std::vector<std::filesystem::path>& normalizedPaths) const;
  void addImageToCollection(std::string_view collectionUuid,
                            std::string_view imageUuid, std::int64_t addedAt);
  [[nodiscard]] std::size_t addImagesToCollection(
      std::string_view collectionUuid,
      const std::vector<std::string>& imageUuids, std::int64_t addedAt);
  void removeImageFromCollection(std::string_view collectionUuid,
                                 std::string_view imageUuid);
  [[nodiscard]] std::size_t removeImagesFromCollection(
      std::string_view collectionUuid,
      const std::vector<std::string>& imageUuids);
  [[nodiscard]] bool imageExists(std::string_view imageUuid) const;
  void deleteDesktopImageRecord(std::string_view imageUuid,
                                std::string_view assetUuid);
  [[nodiscard]] std::optional<DesktopImageAssetReference>
  findDesktopImageAsset(std::string_view imageUuid) const;
  [[nodiscard]] std::vector<DesktopImageAssetReference>
  listDesktopImageAssets() const;
  [[nodiscard]] std::vector<DesktopImageAvailabilityState>
  listDesktopImageAvailabilityUnderPrefix(
      const std::filesystem::path& normalizedRoot) const;
  void updateDesktopImageAvailability(std::string_view imageUuid,
                                      std::string_view availability,
                                      std::int64_t updatedAt);
  void updateDesktopImageAvailabilityBatch(
      const std::vector<DesktopImageAvailabilityUpdate>& updates,
      std::int64_t updatedAt);
  [[nodiscard]] PathRelinkResult relinkPathPrefix(
      std::string_view oldPrefix, std::string_view newPrefix, bool dryRun,
      bool verifyDisk, std::int64_t updatedAt, std::size_t sampleLimit = 10);
  [[nodiscard]] std::size_t collectionImageCount(
      std::string_view collectionUuid) const;
  [[nodiscard]] ImportedModel importModelPackage(
      const inference::ManifestModelPackage& package,
      const ModelImportIdentity& identity);
  [[nodiscard]] std::optional<std::string> findModelUuid(
      const inference::InferenceModelIdentity& identity) const;
  [[nodiscard]] PersistedInferenceResult persistSuccessfulInference(
      const SuccessfulInferenceResult& result);
  void beginCatalogInferenceItems(std::string_view executionUuid,
                                  std::size_t firstOrdinal,
                                  std::size_t count,
                                  std::int64_t startedAt);
  [[nodiscard]] PersistedInferenceResult persistSuccessfulCatalogInferenceItem(
      const SuccessfulCatalogInferenceItem& item);
  void persistFailedCatalogInferenceItem(
      const FailedCatalogInferenceItem& item);
  void finishCatalogInferenceExecution(std::string_view executionUuid,
                                       std::int64_t completedAt);
  void failCatalogInferenceExecution(std::string_view executionUuid,
                                     std::string errorCode,
                                     bool retryable,
                                     std::int64_t completedAt);
  [[nodiscard]] ManualTagBatchResult applyManualTagBatch(
      const ManualTagBatch& batch);
  [[nodiscard]] std::vector<TagSearchResult> searchTags(
      std::string_view query, std::size_t limit) const;
  [[nodiscard]] std::vector<TagSearchResult> findTagsByNames(
      const std::vector<std::string>& names) const;
  [[nodiscard]] std::vector<TagSearchResult> ensureCustomTags(
      const std::vector<std::string>& names, std::int64_t createdAt,
      std::size_t* createdCount = nullptr);
  [[nodiscard]] ImageTagDetails imageTagDetails(
      std::string_view imageUuid) const;
  [[nodiscard]] std::vector<ImageTagDetails> imageTagDetailsBatch(
      const std::vector<std::string>& imageUuids) const;
  [[nodiscard]] CatalogImagePage queryImages(
      const CatalogImageQuery& query,
      std::optional<CatalogQueryCursor> cursor = std::nullopt) const;
  [[nodiscard]] std::vector<CatalogImageSummary> findImageSummaries(
      const std::vector<std::string>& imageUuids) const;
  [[nodiscard]] ImageUserAttributes updateImageUserAttributes(
      std::string_view imageUuid, bool favorite, std::optional<int> rating,
      std::string note, std::int64_t updatedAt);
  void upsertImageGenerationMetadata(const ImageGenerationMetadata& metadata);
  void upsertImageGenerationMetadataBatch(
      const std::vector<ImageGenerationMetadata>& batch);
  [[nodiscard]] std::optional<ImageGenerationMetadata>
  findImageGenerationMetadata(std::string_view imageUuid) const;
  void deleteImageGenerationMetadata(std::string_view imageUuid);

  [[nodiscard]] FingerprintSearch searchFingerprints(
      std::string_view imageUuid, int version, std::size_t limit) const;
  void updateImageFingerprint(const ImageFingerprint& fingerprint);
  [[nodiscard]] std::optional<ImageFingerprint> findImageFingerprint(
      std::string_view imageUuid) const;
  [[nodiscard]] std::vector<std::string> findImagesByExactHash(
      std::string_view algorithm, const std::vector<std::uint8_t>& contentHash,
      std::size_t limit = 100) const;
  [[nodiscard]] DuplicateGroup createDuplicateGroup(
      const NewDuplicateGroup& group);
  [[nodiscard]] std::optional<DuplicateGroup> findDuplicateGroup(
      std::string_view uuid) const;
  [[nodiscard]] std::vector<DuplicateGroup> listDuplicateGroups(
      std::optional<DuplicateGroupStatus> status = std::nullopt,
      std::size_t limit = 100) const;
  void reviewDuplicateGroup(std::string_view uuid, DuplicateGroupStatus status,
                            std::optional<std::string_view> canonicalImageUuid,
                            std::int64_t updatedAt);
  void excludeDuplicatePair(std::string_view imageUuidA,
                            std::string_view imageUuidB,
                            std::int64_t createdAt);
  [[nodiscard]] bool isDuplicatePairExcluded(
      std::string_view imageUuidA, std::string_view imageUuidB) const;

  void upsertImageEmbedding(const ImageEmbeddingInput& embedding);
  [[nodiscard]] std::size_t upsertImageEmbeddings(
      const std::vector<ImageEmbeddingInput>& embeddings);
  [[nodiscard]] std::optional<ImageEmbeddingRecord> findImageEmbedding(
      std::string_view imageUuid, std::string_view modelId,
      std::string_view modelRevision) const;
  [[nodiscard]] std::vector<ImageEmbeddingRecord> findImageEmbeddingsBatch(
      const std::vector<std::string>& imageUuids, std::string_view modelId,
      std::string_view modelRevision) const;
  [[nodiscard]] std::vector<EmbeddingModelSummary> listEmbeddingModels() const;
  [[nodiscard]] std::vector<std::string> listImageUuidsMissingEmbedding(
      std::string_view modelId, std::string_view modelRevision,
      std::size_t limit = 256,
      std::optional<std::string_view> collectionUuid = std::nullopt) const;
  [[nodiscard]] MissingEmbeddingPage listImageUuidsMissingEmbeddingPage(
      std::string_view modelId, std::string_view modelRevision,
      std::size_t limit = 256,
      std::optional<std::string_view> collectionUuid = std::nullopt,
      std::optional<MissingEmbeddingCursor> cursor = std::nullopt) const;
  [[nodiscard]] std::uint64_t countImagesMissingEmbedding(
      std::string_view modelId, std::string_view modelRevision,
      std::optional<std::string_view> collectionUuid = std::nullopt) const;
  [[nodiscard]] std::size_t deleteImageEmbeddingsForModel(
      std::string_view modelId, std::string_view modelRevision);
  [[nodiscard]] SemanticSearchResult searchSemanticEmbeddings(
      const SemanticSearchRequest& request) const;
  [[nodiscard]] std::uint64_t semanticCacheLoadCountForTesting() const noexcept;
  [[nodiscard]] std::vector<SemanticCluster> findSemanticNeighborClusters(
      const SemanticClusterRequest& request) const;

  [[nodiscard]] InferenceExecutionRecord createInferenceExecution(
      const NewInferenceExecution& execution,
      std::size_t maximumActiveJobsPerOwner);
  [[nodiscard]] std::optional<InferenceExecutionRecord> findInferenceExecution(
      std::string_view ownerId, std::string_view requestUuid) const;
  [[nodiscard]] std::optional<InferenceExecutionRecord>
  findInferenceExecutionByUuid(std::string_view ownerId,
                               std::string_view executionUuid) const;
  // Worker-side lookup. Execution UUIDs are globally unique and do not depend
  // on a transport or adapter owner identity.
  [[nodiscard]] std::optional<InferenceExecutionRecord>
  findInferenceExecutionByUuid(std::string_view executionUuid) const;
  [[nodiscard]] PersistedInferenceExecutionResultPage
  listInferenceExecutionResults(std::string_view ownerId,
                                std::string_view executionUuid,
                                std::optional<std::size_t> afterOrdinal,
                                std::size_t limit) const;
  // Atomically creates the existing inference worker job and transitions the
  // execution from awaitingUpload to queued. Equivalent commits reuse the same
  // job UUID; catalog input order and model identity come from the execution.
  // An explicit backend is persisted in the same transaction and cannot be
  // changed by a repeated commit after the worker job has been published.
  [[nodiscard]] Job commitCatalogInferenceExecution(
      std::string_view ownerId, std::string_view requestUuid,
      std::int64_t committedAt, std::string_view requestedBackend = {});
  // Idempotently cancels an uncommitted execution or its active worker job in
  // the same transaction. A terminal worker job is returned unchanged.
  [[nodiscard]] std::optional<Job> cancelCatalogInferenceExecution(
      std::string_view ownerId, std::string_view requestUuid,
      std::int64_t cancelledAt);
  void pauseCatalogInferenceExecution(std::string_view executionUuid,
                                      std::int64_t pausedAt);
  void resumeCatalogInferenceExecution(std::string_view executionUuid,
                                       std::int64_t resumedAt);
  void retryCatalogInferenceExecution(std::string_view executionUuid,
                                      std::int64_t retriedAt);

  [[nodiscard]] Job createJob(const NewJob& job);
  [[nodiscard]] std::optional<Job> findJob(std::string_view uuid) const;
  [[nodiscard]] std::vector<Job> listJobs(
      std::optional<JobStatus> status = std::nullopt,
      std::size_t limit = 100) const;
  [[nodiscard]] std::optional<Job> claimNextJob(std::int64_t startedAt);
  [[nodiscard]] std::optional<Job> claimNextJobOfType(
      std::string_view type, std::int64_t startedAt);
  void updateJobProgress(std::string_view uuid, std::uint64_t completed,
                         std::uint64_t total, std::int64_t updatedAt);
  void updateJobPayload(std::string_view uuid, int payloadVersion,
                        std::string payloadJson, std::int64_t updatedAt);
  void pauseJob(std::string_view uuid, std::int64_t updatedAt);
  void resumeJob(std::string_view uuid, std::int64_t updatedAt);
  void cancelJob(std::string_view uuid, std::int64_t completedAt);
  void succeedJob(std::string_view uuid, std::int64_t completedAt);
  void failJob(std::string_view uuid, std::string errorCode,
               std::string errorMessage, std::int64_t completedAt);
  void retryJob(std::string_view uuid, std::int64_t updatedAt);
  void retryJobFromProgress(std::string_view uuid, std::int64_t updatedAt);
  [[nodiscard]] std::size_t recoverRunningJobs(std::int64_t updatedAt);

 private:
  struct SemanticIndexCache;

  CatalogDatabase(std::filesystem::path path,
                  std::unique_ptr<sqlite3, void (*)(sqlite3*)> connection);
  [[nodiscard]] std::int64_t addDesktopImageAssetUncommitted(
      const NewImageAsset& image,
      std::optional<std::int64_t> collectionId);

  std::filesystem::path path_;
  std::unique_ptr<sqlite3, void (*)(sqlite3*)> connection_;
  mutable std::unique_ptr<SemanticIndexCache> semanticCache_;
};

namespace detail {
// Test-only entry point exposing a post-preflight hook so regression tests can
// deterministically simulate a concurrent writer starting between immutable
// preflight checks and postflight quiescence verification.
[[nodiscard]] CatalogInspection inspectReadOnlyWithPostPreflightHook(
    const std::filesystem::path& path,
    const CatalogInspectionOptions& options,
    const std::function<void()>& afterPreflightHook);
}  // namespace detail

}  // namespace tagger::catalog
